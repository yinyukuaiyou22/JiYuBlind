// Regression tests for net_http.c using a local HTTP server on 127.0.0.1.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <strsafe.h>
#include "net_http.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

static SOCKET g_listen = INVALID_SOCKET;
static int g_port = 0;
static HANDLE g_stop;
static HANDLE g_thread = NULL;
static volatile LONG g_redirect_targets = 0;
static char g_last_request[4096];

static void send_all(SOCKET s, const char* data, int len) {
    int sent = 0;
    while (sent < len) {
        int n = send(s, data + sent, len - sent, 0);
        if (n <= 0) break;
        sent += n;
    }
}

static DWORD WINAPI server_proc(LPVOID param) {
    (void)param;
    char buf[8192];
    while (WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_listen, &fds);
        struct timeval tv;
        tv.tv_sec = 0; tv.tv_usec = 100000;
        int rc = select(0, &fds, NULL, NULL, &tv);
        if (rc <= 0) continue;
        SOCKET c = accept(g_listen, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        int total = 0;
        int header_end = -1;
        int content_len = 0;
        for (;;) {
            int n = recv(c, buf + total, (int)sizeof(buf) - 1 - total, 0);
            if (n <= 0) break;
            total += n;
            buf[total] = 0;
            if (header_end < 0) {
                char* he = strstr(buf, "\r\n\r\n");
                if (he) {
                    header_end = (int)(he - buf) + 4;
                    const char* cl = strstr(buf, "Content-Length:");
                    if (!cl) cl = strstr(buf, "content-length:");
                    if (cl) content_len = atoi(cl + 15);
                }
            }
            if (header_end >= 0 && total >= header_end + content_len) break;
        }
        if (total > 0) {
            if (total >= (int)sizeof(g_last_request)) total = sizeof(g_last_request) - 1;
            memcpy(g_last_request, buf, total);
            g_last_request[total] = 0;
            if (strstr(buf, "GET /echo ") != NULL) InterlockedIncrement(&g_redirect_targets);
            if (strstr(buf, "POST /post ") != NULL) {
                char resp[512];
                char body[4096] = { 0 };
                const char* data = (header_end >= 0) ? buf + header_end : "";
                int blen = content_len;
                if (blen > (int)sizeof(body) - 1) blen = (int)sizeof(body) - 1;
                if (blen > 0) memcpy(body, data, blen);
                int n = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
                    (unsigned)strlen(body), body);
                send_all(c, resp, n);
            }
            else if (strstr(buf, "GET /redirect ") != NULL) {
                const char* resp = "HTTP/1.1 302 Found\r\nLocation: /echo\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(c, resp, (int)strlen(resp));
            }
            else if (strstr(buf, "GET /large ") != NULL) {
                char resp[4096];
                int n = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Length: 2000\r\nConnection: close\r\n\r\n");
                send_all(c, resp, n);
                char block[2000];
                memset(block, 'X', sizeof(block));
                send_all(c, block, sizeof(block));
            }
            else if (strstr(buf, "GET /slow ") != NULL) {
                // Hold the response until the client times out. Teardown wakes
                // the server immediately, even when the client fails early.
                // The watchdog is deliberately well beyond WinHTTP timer
                // granularity. If the client ignores its timeout it gets a
                // real response and the test fails, instead of hanging.
                WaitForSingleObject(g_stop, 15000);
                const char* resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
                send_all(c, resp, (int)strlen(resp));
            }
            else {
                const char* resp =
                    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                    "X-JYB-Sig: dGVzdC1zaWduYXR1cmU=\r\n"
                    "Content-Length: 10\r\nConnection: close\r\n\r\nhello-body";
                send_all(c, resp, (int)strlen(resp));
            }
        }
        shutdown(c, SD_SEND);
        closesocket(c);
    }
    return 0;
}

static bool start_server(void) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listen == INVALID_SOCKET) return false;
    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(g_listen, (struct sockaddr*)&addr, sizeof(addr)) != 0) return false;
    int len = sizeof(addr);
    if (getsockname(g_listen, (struct sockaddr*)&addr, &len) != 0) return false;
    g_port = ntohs(addr.sin_port);
    if (listen(g_listen, SOMAXCONN) != 0) return false;
    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_stop) return false;
    g_thread = CreateThread(NULL, 0, server_proc, NULL, 0, NULL);
    return g_thread != NULL;
}

static void stop_server(void) {
    SetEvent(g_stop);
    if (g_thread) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    CloseHandle(g_stop);
    WSACleanup();
}

static void url_for(wchar_t* out, size_t cap, const wchar_t* path) {
    StringCchPrintfW(out, cap, L"http://127.0.0.1:%d%s", g_port, path);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    bool ready = start_server();
    CHECK(ready, "local test server starts");
    if (!ready) return 1;

    struct jyb_http_resp resp;
    DWORD err = 0;
    wchar_t url[512];

    // GET with query + custom headers; query must be preserved, signature header captured.
    url_for(url, 512, L"/update/check?channel=friends&arch=x64&version=1.2.1");
    CHECK(jyb_http_get(url, L"X-JYB-Update-Key: abc123\r\nAccept: application/json\r\n",
                       5000, 4096, &resp, &err) == true, "HTTP localhost GET succeeds");
    CHECK(resp.status == 200, "status 200 parsed");
    CHECK(resp.body != NULL && resp.body_len == 10 && memcmp(resp.body, "hello-body", 10) == 0,
          "response body read");
    CHECK(strcmp(resp.sig, "dGVzdC1zaWduYXR1cmU=") == 0, "X-JYB-Sig captured");
    CHECK(strstr(g_last_request, "GET /update/check?channel=friends&arch=x64&version=1.2.1 HTTP/") != NULL,
          "query string preserved in request target");
    CHECK(strstr(g_last_request, "X-JYB-Update-Key: abc123") != NULL, "custom request header sent");
    jyb_http_resp_free(&resp);
    CHECK(resp.body == NULL && resp.status == 0, "resp_free resets fields");

    // localhost and POST body forwarding.
    StringCchPrintfW(url, 512, L"http://localhost:%d/post", g_port);
    CHECK(jyb_http_post(url, L"Content-Type: text/plain\r\n", "payload=123",
                        (DWORD)strlen("payload=123"), 5000, 4096, &resp, &err) == true,
          "POST to localhost succeeds");
    CHECK(resp.status == 200 && resp.body != NULL &&
          strcmp(resp.body, "payload=123") == 0, "POST body forwarded");
    jyb_http_resp_free(&resp);

    // Response exceeding max_body is rejected, not truncated.
    url_for(url, 512, L"/large");
    CHECK(jyb_http_get(url, L"", 5000, 1000, &resp, &err) == false, "oversized body rejected");
    CHECK(err == ERROR_MORE_DATA, "oversized body error is ERROR_MORE_DATA");
    CHECK(resp.body == NULL, "oversized body leaves no partial body");

    // Non-localhost plain HTTP is refused before any network request.
    CHECK(jyb_http_get(L"http://example.com/update/check", L"", 5000, 4096, &resp, &err) == false,
          "non-localhost HTTP refused");
    CHECK(err == ERROR_ACCESS_DENIED, "non-localhost HTTP error is access denied");

    // Redirects are not followed.
    url_for(url, 512, L"/redirect");
    CHECK(jyb_http_get(url, L"", 5000, 4096, &resp, &err) == true, "redirect response returned as-is");
    CHECK(resp.status == 302, "redirect status preserved");
    jyb_http_resp_free(&resp);
    CHECK(g_redirect_targets == 0, "redirect target not requested");

    // Timeout returns failure with an error code.
    url_for(url, 512, L"/slow");
    CHECK(jyb_http_get(url, L"", 1000, 4096, &resp, &err) == false, "slow server times out");
    CHECK(err == ERROR_WINHTTP_TIMEOUT, "slow response reports a receive timeout");

    // Offline server (closed port) fails quickly.
    stop_server();
    url_for(url, 512, L"/echo");
    CHECK(jyb_http_get(url, L"", 2000, 4096, &resp, &err) == false, "closed port fails offline");

    printf("test_net: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
