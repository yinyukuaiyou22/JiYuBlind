// Integration test: real telemetry rotation code + synthetic data + diag body build/upload.
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include "lilith_is_all_you_need.h"
#include "telemetry.c"
#include "diag.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- diag dependencies ---------------------------------------------------
static int g_net_fail = 0;
static DWORD g_net_status = 200;
static int g_post_calls = 0;
static char g_post_body[600 * 1024];
static DWORD g_post_len = 0;
static wchar_t g_diag_text[200];
static int g_balloons = 0;

void notify_set_diag_text(const wchar_t* text) {
    if (text) StringCchCopyW(g_diag_text, ARRAYSIZE(g_diag_text), text);
    else g_diag_text[0] = L'\0';
}
void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text,
                          DWORD flags) {
    (void)ctx; (void)title; (void)text; (void)flags;
    g_balloons++;
}
void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (out) ZeroMemory(out, sizeof(*out));
}

bool jyb_http_post(const wchar_t* url, const wchar_t* headers, const void* body,
                   DWORD body_len, DWORD timeout_ms, DWORD max_body,
                   struct jyb_http_resp* out, DWORD* out_err) {
    (void)url; (void)headers; (void)timeout_ms; (void)max_body;
    g_post_calls++;
    g_post_len = 0;
    if (body != NULL && body_len > 0) {
        DWORD cap = (DWORD)(sizeof(g_post_body) - 1);
        g_post_len = body_len < cap ? body_len : cap;
        memcpy(g_post_body, body, g_post_len);
        g_post_body[g_post_len] = '\0';
    }
    if (out) {
        ZeroMemory(out, sizeof(*out));
        out->status = g_net_status;
    }
    if (g_net_fail) {
        if (out_err) *out_err = 12002;
        return false;
    }
    return true;
}
void jyb_http_resp_free(struct jyb_http_resp* r) {
    if (r && r->body) {
        HeapFree(GetProcessHeap(), 0, r->body);
        r->body = NULL;
    }
}

// ---- isolated filesystem helpers ----------------------------------------
static wchar_t g_test_root[MAX_PATH];

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool is_under_own_root(const wchar_t* path) {
    size_t n = wcslen(g_test_root);
    if (n == 0 || path == NULL) return false;
    return _wcsnicmp(path, g_test_root, n) == 0 && (path[n] == L'\\' || path[n] == L'\0');
}

static void remove_tree(const wchar_t* path) {
    if (!is_under_own_root(path)) return;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(path);
        else DeleteFileW(path);
        return;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        wchar_t pattern[MAX_PATH];
        StringCchPrintfW(pattern, MAX_PATH, L"%s\\*", path);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                wchar_t child[MAX_PATH];
                StringCchPrintfW(child, MAX_PATH, L"%s\\%s", path, fd.cFileName);
                remove_tree(child);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(path);
    }
    else {
        DeleteFileW(path);
    }
}

static bool file_size_of(const wchar_t* path, unsigned long long* out) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (out) *out = 0;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return false;
    if (out) *out = ((unsigned long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    return true;
}

static DWORD count_lines(const char* body, DWORD len) {
    DWORD n = 0;
    for (DWORD i = 0; i < len; i++) if (body[i] == '\n') n++;
    return n;
}

static bool body_lines_complete(const char* body, DWORD len) {
    DWORD pos = 0;
    while (pos < len) {
        DWORD end = pos;
        while (end < len && body[end] != '\n') end++;
        if (end == pos) return false;
        DWORD last = end;
        if (last > pos && body[last - 1] == '\r') last--;
        if (last - pos < 2 || body[pos] != '{' || body[last - 1] != '}') return false;
        pos = end + 1;
    }
    return len > 0 && body[len - 1] == '\n';
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(g_test_root, MAX_PATH, L"%sjyb_test_rotation_%lu_%lu", tmp,
                     (unsigned long)GetCurrentThreadId(), (unsigned long)GetTickCount64());
    if (!make_dir(g_test_root)) return 2;
    SetEnvironmentVariableW(L"LOCALAPPDATA", g_test_root);

    wchar_t rootdir[MAX_PATH], logdir[MAX_PATH], outbox[MAX_PATH];
    StringCchPrintfW(rootdir, MAX_PATH, L"%s\\JiYuBlind", g_test_root);
    StringCchPrintfW(logdir, MAX_PATH, L"%s\\logs", rootdir);
    StringCchPrintfW(outbox, MAX_PATH, L"%s\\outbox", rootdir);
    CHECK(make_dir(rootdir), "isolated telemetry root created");
    CHECK(make_dir(logdir), "isolated log directory created");
    CHECK(make_dir(outbox), "isolated outbox directory created");

    StringCchCopyW(g_logdir, ARRAYSIZE(g_logdir), logdir);
    StringCchCopyW(g_outbox, ARRAYSIZE(g_outbox), outbox);
    StringCchCopyA(g_sid, sizeof(g_sid), "rotationsid");
    StringCchCopyA(g_osver, sizeof(g_osver), "10.0.test");
    StringCchCopyW(g_url, ARRAYSIZE(g_url), L"https://example.invalid/ingest");
    StringCchCopyW(g_key, ARRAYSIZE(g_key), L"fake-test-key");
    g_mode = JYB_TEL_MODE_OFF;
    g_logfile = INVALID_HANDLE_VALUE;
    g_logsize = 0;
    tel_log_open();
    CHECK(g_logfile != INVALID_HANDLE_VALUE, "real telemetry log opened in isolated directory");

    wchar_t p1[MAX_PATH], p2[MAX_PATH], pcur[MAX_PATH];
    StringCchPrintfW(p1, MAX_PATH, L"%s\\telemetry.1.jsonl", logdir);
    StringCchPrintfW(p2, MAX_PATH, L"%s\\telemetry.2.jsonl", logdir);
    StringCchPrintfW(pcur, MAX_PATH, L"%s\\telemetry.jsonl", logdir);

    const char* marker = "FAKE_WINDOW_TITLE 秘密中文标题";
    char msg[150];
    StringCchPrintfA(msg, sizeof(msg), "%s padding-0123456789-0123456789-0123456789-0123456789", marker);
    long last_seq = 0;
    for (long i = 1; i <= 60000; i++) {
        struct tel_ev e;
        ZeroMemory(&e, sizeof(e));
        e.level = 1;
        e.pid = 4321;
        e.a = i;
        e.b = i % 7;
        e.c = 0;
        StringCchCopyA(e.ev, sizeof(e.ev), "guard.summary");
        StringCchCopyA(e.img, sizeof(e.img), "safeapp.exe");
        StringCchCopyA(e.msg, sizeof(e.msg), msg);
        tel_emit(&e);
        last_seq = i;
        if ((i % 200) == 0) {
            unsigned long long s2 = 0;
            if (file_size_of(p2, &s2) && s2 > 0) break;
        }
    }
    CHECK(g_logsize > 0, "current telemetry log has newest complete records");
    if (g_logfile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logfile);
        g_logfile = INVALID_HANDLE_VALUE;
    }
    unsigned long long s1 = 0, s2 = 0, scur = 0;
    CHECK(file_size_of(p1, &s1) && s1 >= 4ull * 1024 * 1024,
          "rotation 1 file reached real 4 MiB threshold");
    CHECK(file_size_of(p2, &s2) && s2 >= 4ull * 1024 * 1024,
          "rotation 2 file shows multi-file rotation history");
    CHECK(file_size_of(pcur, &scur) && scur > 0, "current telemetry log remains after rotations");
    printf("INFO rotation files .2=%llu .1=%llu current=%llu last_seq=%ld\n",
           s2, s1, scur, last_seq);

    wchar_t state[MAX_PATH];
    StringCchPrintfW(state, MAX_PATH, L"%s\\diag_state.ini", rootdir);
    DeleteFileW(state);

    // Real diag builder reads the rotated multi-file logs produced above.
    g_mode = JYB_TEL_MODE_ALL;
    struct context ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    char* body = NULL;
    DWORD body_len = 0, out_lines = 0;
    char out_t[40] = { 0 };
    CHECK(diag_build_body(&ctx, &body, &body_len, &out_lines, out_t, sizeof(out_t)),
          "diag build body succeeds on real rotated logs");
    CHECK(body != NULL, "diagnostic build returns a body");
    if (body != NULL) {
        char latest[64];
        StringCchPrintfA(latest, sizeof(latest), "\"a\":%ld,", last_seq);
        CHECK(body_len <= DIAG_MAX_BODY, "upload body stays within 512 KiB cap");
        CHECK(count_lines(body, body_len) == out_lines,
              "out_lines equals actual complete body line count");
        CHECK(body_lines_complete(body, body_len), "upload body contains complete JSON lines only");
        CHECK(strstr(body, latest) != NULL, "latest complete record is retained at body tail");
        CHECK(strstr(body, "\"a\":1,") == NULL, "oldest records were cropped from capped body");
        CHECK(strstr(body, marker) == NULL && strstr(body, "FAKE_WINDOW_TITLE") == NULL &&
              strstr(body, "秘密中文标题") == NULL,
              "synthetic window title marker is absent from upload body");
        printf("INFO rotation body bytes=%lu lines=%lu newest_seq=%ld\n",
               (unsigned long)body_len, (unsigned long)out_lines, last_seq);
        HeapFree(GetProcessHeap(), 0, body);
        body = NULL;
    }

    // Network failure and HTTP 500 do not advance checkpoint.
    g_net_fail = 1; g_net_status = 200;
    CHECK(diag_upload_now(&ctx, false) == false, "network failure returns false");
    wchar_t last_w[80] = { 0 };
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_w, ARRAYSIZE(last_w), state);
    CHECK(last_w[0] == L'\0', "network failure does not advance last_t");
    CHECK(g_post_calls == 1 && strstr(g_post_body, marker) == NULL,
          "failed upload attempted once with sanitized body only");

    g_net_fail = 0; g_net_status = 500;
    CHECK(diag_upload_now(&ctx, false) == false, "HTTP 500 returns false");
    last_w[0] = L'\0';
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_w, ARRAYSIZE(last_w), state);
    CHECK(last_w[0] == L'\0', "HTTP 500 does not advance last_t");
    CHECK(g_post_calls == 2 && strstr(g_post_body, marker) == NULL,
          "HTTP 500 retry body remains sanitized");

    g_net_status = 200;
    CHECK(diag_upload_now(&ctx, false) == true, "retry after failure succeeds on HTTP 200");
    last_w[0] = L'\0';
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_w, ARRAYSIZE(last_w), state);
    CHECK(last_w[0] != L'\0', "HTTP 200 advances last_t checkpoint");
    CHECK(g_post_calls == 3 && g_post_len <= DIAG_MAX_BODY &&
          count_lines(g_post_body, g_post_len) > 1 &&
          strstr(g_post_body, marker) == NULL,
          "successful retry uploads complete capped body with zero sensitive markers");

    // Next build after checkpoint has no new records: only snapshot line.
    CHECK(diag_build_body(&ctx, &body, &body_len, &out_lines, out_t, sizeof(out_t)),
          "second diag build succeeds after checkpoint");
    CHECK(body != NULL, "diagnostic build returns a body");
    if (body != NULL) {
        CHECK(out_lines == 1 && count_lines(body, body_len) == 1,
              "checkpoint leaves only one snapshot line when no new records exist");
        CHECK(strstr(body, marker) == NULL, "snapshot-only body has no title marker");
        printf("INFO rotation post-checkpoint body bytes=%lu lines=%lu\n",
               (unsigned long)body_len, (unsigned long)out_lines);
        HeapFree(GetProcessHeap(), 0, body);
    }

    // Simulated upload after panel-style local data: existing diagnostic fields
    // (img/a/b/c) remain, while panel-added title/position/label fields are
    // never uploaded because diag rebuilds only allowlisted fields.
    {
        const char* panel_line =
            "{\"t\":\"9999-12-31T23:59:59.999Z\",\"sid\":\"privacysid\",\"ver\":\"1.2.1\","
            "\"os\":\"10.0.test\",\"arch\":\"x64\",\"comp\":\"app\",\"ev\":\"panel.list\","
            "\"img\":\"FakeAppA.exe\",\"lvl\":1,\"a\":7,\"b\":8,\"c\":0,"
            "\"msg\":\"[FakeAppA.exe · 位置 100,120] DupTitleMarker\","
            "\"title\":\"DupTitleMarker\",\"pos\":\"100,120\","
            "\"panel_label\":\"[FakeAppA.exe · 位置 100,120] DupTitleMarker\"}\n";
        HANDLE h = CreateFileW(pcur, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(h != INVALID_HANDLE_VALUE, "append synthetic panel log line");
        if (h != INVALID_HANDLE_VALUE) {
            DWORD wr = 0;
            BOOL ok = WriteFile(h, panel_line, (DWORD)strlen(panel_line), &wr, NULL);
            CloseHandle(h);
            CHECK(ok && wr == (DWORD)strlen(panel_line), "synthetic panel log line written");
        }
        CHECK(diag_build_body(&ctx, &body, &body_len, &out_lines, out_t, sizeof(out_t)),
              "diag build body succeeds after synthetic panel log");
        CHECK(body != NULL, "diagnostic build returns a body");
        if (body != NULL) {
            CHECK(strstr(body, "\"img\":\"FakeAppA.exe\"") != NULL &&
                  strstr(body, "\"a\":7") != NULL,
                  "existing diagnostic fields remain allowlisted");
            CHECK(strstr(body, "\"msg\"") == NULL && strstr(body, "\"title\"") == NULL &&
                  strstr(body, "\"pos\"") == NULL && strstr(body, "\"panel_label\"") == NULL &&
                  strstr(body, "DupTitleMarker") == NULL && strstr(body, "100,120") == NULL &&
                  strstr(body, "位置") == NULL,
                  "panel-added title/position/app label fields are absent from upload body");
            printf("INFO privacy synthetic body bytes=%lu lines=%lu\n",
                   (unsigned long)body_len, (unsigned long)out_lines);
            HeapFree(GetProcessHeap(), 0, body);
            body = NULL;
        }
    }

    if (g_logfile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logfile);
        g_logfile = INVALID_HANDLE_VALUE;
    }
    remove_tree(g_test_root);
    printf("test_rotation: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
