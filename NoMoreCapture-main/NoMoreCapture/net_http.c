// net_http.c —— update/diag 共用的同步 WinHTTP 小封装
// 只允许 HTTPS（localhost 测试例外）；禁用重定向；响应体有硬上限，防恶意服务端拖爆内存。
#define _CRT_SECURE_NO_WARNINGS

#include "net_http.h"
#include <winhttp.h>
#include <strsafe.h>
#include <string.h>
#include "telemetry.h"

#pragma comment(lib, "winhttp.lib")

static bool jyb_is_local_host(const wchar_t* host) {
    return _wcsicmp(host, L"localhost") == 0 ||
           wcscmp(host, L"127.0.0.1") == 0 ||
           wcscmp(host, L"[::1]") == 0;
}

void jyb_http_resp_free(struct jyb_http_resp* r) {
    if (r == NULL) return;
    if (r->body != NULL) {
        HeapFree(GetProcessHeap(), 0, r->body);
        r->body = NULL;
    }
    r->body_len = 0;
    r->status = 0;
    r->sig[0] = '\0';
}

static void set_utf8_from_wide(const wchar_t* src, char* dst, int cap) {
    if (dst == NULL || cap <= 0) return;
    dst[0] = '\0';
    if (src == NULL || src[0] == L'\0') return;
    WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL);
    dst[cap - 1] = '\0';
}

bool jyb_http_request(const wchar_t* method,
                      const wchar_t* url,
                      const wchar_t* headers,
                      const void* body,
                      DWORD body_len,
                      DWORD timeout_ms,
                      DWORD max_body,
                      struct jyb_http_resp* out,
                      DWORD* out_err)
{
    URL_COMPONENTS uc;
    wchar_t host[256] = { 0 };
    wchar_t path[1024] = { 0 };
    wchar_t extra[1024] = { 0 };
    wchar_t target[2048] = { 0 };
    HINTERNET session = NULL;
    HINTERNET conn = NULL;
    HINTERNET req = NULL;
    DWORD status = 0;
    DWORD slen = sizeof(status);
    DWORD err = 0;
    bool ok = false;
    bool result = false;
    char* buf = NULL;
    DWORD buf_len = 0;

    if (out == NULL || method == NULL || url == NULL) {
        if (out_err) *out_err = ERROR_INVALID_PARAMETER;
        return false;
    }
    ZeroMemory(out, sizeof(*out));
    if (max_body == 0) max_body = 64 * 1024;
    if (timeout_ms == 0) timeout_ms = 15000;

    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)(sizeof(host) / sizeof(host[0])) - 1;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)(sizeof(path) / sizeof(path[0])) - 1;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = (DWORD)(sizeof(extra) / sizeof(extra[0])) - 1;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) {
        err = GetLastError();
        goto done;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS &&
        !(uc.nScheme == INTERNET_SCHEME_HTTP && jyb_is_local_host(host))) {
        err = ERROR_ACCESS_DENIED;   /* 生产只允许 HTTPS */
        goto done;
    }
    if (path[0] != L'\0' && extra[0] != L'\0') {
        if (FAILED(StringCchPrintfW(target, sizeof(target) / sizeof(target[0]), L"%s%s", path, extra))) {
            err = ERROR_INSUFFICIENT_BUFFER;
            goto done;
        }
    }
    else if (path[0] != L'\0') {
        StringCchCopyW(target, sizeof(target) / sizeof(target[0]), path);
    }
    else if (extra[0] != L'\0') {
        StringCchPrintfW(target, sizeof(target) / sizeof(target[0]), L"/%s", extra);
    }
    else {
        StringCchCopyW(target, sizeof(target) / sizeof(target[0]), L"/");
    }

    session = WinHttpOpen(L"JiYuBlind/" JYB_VERSION_WSTR, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == NULL) { err = GetLastError(); goto done; }
    WinHttpSetTimeouts(session, 5000, 5000, 10000, (int)timeout_ms);

    conn = WinHttpConnect(session, host, (WORD)uc.nPort, 0);
    if (conn == NULL) { err = GetLastError(); goto done; }

    req = WinHttpOpenRequest(conn, method,
                             target,
                             NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0);
    if (req == NULL) { err = GetLastError(); goto done; }
    {
        DWORD disable = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
    }

    ok = WinHttpSendRequest(req, headers, (DWORD)-1L,
                            (LPVOID)body, body_len, body_len, 0);
    if (!ok) { err = GetLastError(); goto done; }
    ok = WinHttpReceiveResponse(req, NULL);
    if (!ok) { err = GetLastError(); goto done; }

    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             NULL, &status, &slen, NULL)) {
        err = GetLastError();
        goto done;
    }

    /* 捕获签名响应头（请求失败时为 0 字节，不视为错误） */
    {
        wchar_t sigw[512] = { 0 };
        DWORD siglen = sizeof(sigw);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, L"X-JYB-Sig",
                                sigw, &siglen, WINHTTP_HEADER_NAME_BY_INDEX)) {
            set_utf8_from_wide(sigw, out->sig, (int)sizeof(out->sig));
        }
    }

    for (;;) {
        DWORD avail = 0;
        DWORD got = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) { err = GetLastError(); goto done; }
        if (avail == 0) break;
        if (avail > max_body || buf_len > max_body - avail) {
            err = ERROR_MORE_DATA;
            goto done;
        }
        {
            SIZE_T new_size = (SIZE_T)buf_len + avail + 1;
            char* nb = buf == NULL
                ? (char*)HeapAlloc(GetProcessHeap(), 0, new_size)
                : (char*)HeapReAlloc(GetProcessHeap(), 0, buf, new_size);
            if (nb == NULL) { err = ERROR_OUTOFMEMORY; goto done; }
            buf = nb;
        }
        if (!WinHttpReadData(req, buf + buf_len, avail, &got)) { err = GetLastError(); goto done; }
        if (got == 0) break;
        buf_len += got;
    }
    if (buf == NULL) {
        buf = (char*)HeapAlloc(GetProcessHeap(), 0, 1);
        if (buf == NULL) { err = ERROR_OUTOFMEMORY; goto done; }
    }
    buf[buf_len] = '\0';
    out->status = status;
    out->body = buf;
    out->body_len = buf_len;
    buf = NULL;
    result = true;

done:
    if (buf != NULL) HeapFree(GetProcessHeap(), 0, buf);
    if (req != NULL) WinHttpCloseHandle(req);
    if (conn != NULL) WinHttpCloseHandle(conn);
    if (session != NULL) WinHttpCloseHandle(session);
    if (!result) {
        out->status = 0;
        out->body = NULL;
        out->body_len = 0;
        out->sig[0] = '\0';
        if (out_err) *out_err = err ? err : GetLastError();
    }
    else if (out_err) {
        *out_err = 0;
    }
    return result;
}

bool jyb_http_get(const wchar_t* url, const wchar_t* headers, DWORD timeout_ms,
                  DWORD max_body, struct jyb_http_resp* out, DWORD* out_err) {
    return jyb_http_request(L"GET", url, headers, NULL, 0, timeout_ms, max_body, out, out_err);
}

bool jyb_http_post(const wchar_t* url, const wchar_t* headers, const void* body,
                   DWORD body_len, DWORD timeout_ms, DWORD max_body,
                   struct jyb_http_resp* out, DWORD* out_err) {
    return jyb_http_request(L"POST", url, headers, body, body_len, timeout_ms, max_body, out, out_err);
}
