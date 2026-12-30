// Regression tests for diag.c with a simulated upload endpoint and fake clock.
#define _CRT_SECURE_NO_WARNINGS

#define GetTickCount test_GetTickCount
#include "lilith_is_all_you_need.h"
#include "diag.c"
#undef GetTickCount

#include "guard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- test doubles --------------------------------------------------------
static volatile LONG g_fake_tick = 100000;
DWORD WINAPI test_GetTickCount(void) {
    return (DWORD)InterlockedCompareExchange(&g_fake_tick, 0, 0);
}
static void set_fake_tick(DWORD v) { InterlockedExchange(&g_fake_tick, (LONG)v); }
static void add_fake_tick(DWORD delta) { InterlockedExchangeAdd(&g_fake_tick, (LONG)delta); }

static wchar_t g_tel_url[512] = L"http://127.0.0.1:9/ingest";
static wchar_t g_tel_key[128] = L"test-diag-key";
static int g_tel_mode = 1;
static const char* g_tel_sid = "testsid";
static const char* g_tel_osver = "10.0.0";
static wchar_t g_logdir[MAX_PATH];

static volatile LONG g_upload_calls = 0;
static volatile LONG g_upload_status = 200;
static volatile LONG g_upload_network_fail = 0;
static DWORD g_upload_err = 12002;
static char g_last_url[1024];
static char g_last_headers[1024];
static DWORD g_last_body_len = 0;
static int g_body_has_title = 0;
static char g_last_body[65536];

static wchar_t g_diag_text[200];
static wchar_t g_balloon_text[320];
static int g_balloon_count = 0;
static int g_tel_events = 0;

const wchar_t* tel_get_log_dir(void) { return g_logdir; }
const wchar_t* tel_get_url(void) { return g_tel_url; }
const wchar_t* tel_get_key(void) { return g_tel_key; }
const char* tel_get_sid(void) { return g_tel_sid; }
const char* tel_get_osver(void) { return g_tel_osver; }
int tel_get_mode(void) { return g_tel_mode; }
void tel_wake_writer(void) {}
void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    (void)level; (void)ev; (void)img; (void)msg; (void)a; (void)b; (void)c;
    InterlockedIncrement(&g_tel_events);
}

void notify_set_diag_text(const wchar_t* text) {
    if (text) StringCchCopyW(g_diag_text, ARRAYSIZE(g_diag_text), text);
    else g_diag_text[0] = 0;
}
void notify_set_update_text(const wchar_t* text) { (void)text; }
void notify_set_notice_text(const wchar_t* text) { (void)text; }
void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)flags;
    InterlockedIncrement((LONG*)&g_balloon_count);
    if (text) StringCchCopyW(g_balloon_text, ARRAYSIZE(g_balloon_text), text);
    else g_balloon_text[0] = 0;
}
void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)text; (void)flags;
}
void notify_refresh_status(struct context* ctx) { (void)ctx; }
void notify_refresh_status_async(struct context* ctx) { (void)ctx; }

void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (out) ZeroMemory(out, sizeof(*out));
}

static void wide_to_ansi(const wchar_t* w, char* out, int cap) {
    if (!w) { out[0] = 0; return; }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
}

bool jyb_http_post(const wchar_t* url, const wchar_t* headers, const void* body,
                   DWORD body_len, DWORD timeout_ms, DWORD max_body,
                   struct jyb_http_resp* out, DWORD* out_err) {
    (void)timeout_ms; (void)max_body;
    InterlockedIncrement(&g_upload_calls);
    wide_to_ansi(url, g_last_url, sizeof(g_last_url));
    wide_to_ansi(headers, g_last_headers, sizeof(g_last_headers));
    g_last_body_len = body_len;
    g_body_has_title = 0;
    g_last_body[0] = 0;
    if (body && body_len) {
        // The test log line intentionally contains a fake window title; diag.c
        // must upload only allowlisted fields and never copy it into the body.
        const char* b = (const char*)body;
        if (strstr(b, "FAKE_WINDOW_TITLE") != NULL) g_body_has_title = 1;
        DWORD copy = body_len < sizeof(g_last_body) - 1 ? body_len : (DWORD)sizeof(g_last_body) - 1;
        memcpy(g_last_body, body, copy);
        g_last_body[copy] = 0;
    }
    if (out) {
        ZeroMemory(out, sizeof(*out));
        out->status = (DWORD)InterlockedCompareExchange(&g_upload_status, 0, 0);
    }
    if (InterlockedCompareExchange(&g_upload_network_fail, 0, 0) != 0) {
        if (out_err) *out_err = g_upload_err;
        return false;
    }
    return true;
}
bool jyb_http_get(const wchar_t* url, const wchar_t* headers, DWORD timeout_ms,
                  DWORD max_body, struct jyb_http_resp* out, DWORD* out_err) {
    (void)url; (void)headers; (void)timeout_ms; (void)max_body; (void)out; (void)out_err;
    return false;
}
bool jyb_http_request(const wchar_t* method, const wchar_t* url, const wchar_t* headers,
                      const void* body, DWORD body_len, DWORD timeout_ms, DWORD max_body,
                      struct jyb_http_resp* out, DWORD* out_err) {
    (void)method; (void)url; (void)headers; (void)body; (void)body_len; (void)timeout_ms;
    (void)max_body; (void)out; (void)out_err;
    return false;
}
void jyb_http_resp_free(struct jyb_http_resp* r) {
    if (r && r->body) { HeapFree(GetProcessHeap(), 0, r->body); r->body = NULL; }
}

// ---- helpers -------------------------------------------------------------
static wchar_t g_root[MAX_PATH];

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool is_under_own_root(const wchar_t* path) {
    size_t n = wcslen(g_root);
    if (n == 0 || path == NULL) return false;
    return _wcsnicmp(path, g_root, n) == 0 && (path[n] == L'\\' || path[n] == L'\0');
}

/* Cleanup is limited to the unique directory created by this test under %TEMP%.
   Reparse points (links/junctions) are removed as links and never traversed. */
static void remove_tree(const wchar_t* path) {
    if (!is_under_own_root(path)) return;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        DeleteFileW(path);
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
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(child);
                    else DeleteFileW(child);
                }
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(child);
                else DeleteFileW(child);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(path);
    }
    else {
        DeleteFileW(path);
    }
}

static bool write_file_utf8(const wchar_t* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, text, (DWORD)strlen(text), &written, NULL);
    CloseHandle(h);
    return ok != FALSE;
}

static void reset_globals(void) {
    InterlockedExchange(&g_upload_calls, 0);
    InterlockedExchange(&g_upload_status, 200);
    InterlockedExchange(&g_upload_network_fail, 0);
    g_last_url[0] = 0; g_last_headers[0] = 0; g_last_body_len = 0; g_body_has_title = 0;
    g_last_body[0] = 0;
    g_diag_text[0] = 0; g_balloon_text[0] = 0; g_balloon_count = 0; g_tel_events = 0;
    g_tel_mode = 1;
    StringCchCopyW(g_tel_url, ARRAYSIZE(g_tel_url), L"http://127.0.0.1:9/ingest");
    StringCchCopyW(g_tel_key, ARRAYSIZE(g_tel_key), L"test-diag-key");
    SetEnvironmentVariableW(L"JYB_DIAG_INTERVAL_MIN", NULL);
}

static void case_dir(const wchar_t* root, const wchar_t* name, wchar_t* out, size_t cap) {
    StringCchPrintfW(out, cap, L"%s\\%s", root, name);
    remove_tree(out);
    make_dir(out);
    SetEnvironmentVariableW(L"LOCALAPPDATA", out);
    wchar_t appdir[MAX_PATH], logs[MAX_PATH];
    StringCchPrintfW(appdir, MAX_PATH, L"%s\\JiYuBlind", out);
    StringCchPrintfW(logs, MAX_PATH, L"%s\\logs", appdir);
    make_dir(appdir);
    make_dir(logs);
    StringCchCopyW(g_logdir, MAX_PATH, logs);
    reset_globals();
}

static void state_ini_path(wchar_t* out, size_t cap) {
    wchar_t base[MAX_PATH] = { 0 };
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    StringCchPrintfW(out, cap, L"%s\\JiYuBlind\\diag_state.ini", base);
}

static bool text_contains(const wchar_t* hay, const wchar_t* needle) {
    return hay != NULL && wcsstr(hay, needle) != NULL;
}

static void write_log_lines(wchar_t* path, const char* content) {
    CHECK(write_file_utf8(path, content), "write test log file");
}

static bool wait_uploads(long want, DWORD timeout_ms) {
    (void)timeout_ms;
    for (int i = 0; i < 200; i++) {
        if (InterlockedCompareExchange(&g_upload_calls, 0, 0) >= want) return true;
        Sleep(10);
    }
    return false;
}

// ---- tests ---------------------------------------------------------------
static void test_build_body_incremental(const wchar_t* root) {
    wchar_t dir[MAX_PATH], logfile[MAX_PATH], state[MAX_PATH];
    case_dir(root, L"body", dir, MAX_PATH);
    StringCchPrintfW(logfile, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);
    const char* lines =
        "{\"t\":\"2026-01-01T00:00:01.000Z\",\"ev\":\"a\",\"msg\":\"FAKE_WINDOW_TITLE line1\"}\n"
        "{\"t\":\"2026-01-01T00:00:02.000Z\",\"ev\":\"b\",\"msg\":\"line2\"}\n"
        "{\"t\":\"unterminated\n";
    write_log_lines(logfile, lines);
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    char* body = NULL; DWORD len = 0, count = 0; char now_t[40] = { 0 };
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "build body succeeds");
    CHECK(body != NULL && strstr(body, "\"ev\":\"a\"") != NULL && strstr(body, "\"ev\":\"b\"") != NULL,
          "all new valid timestamped events included");
    CHECK(body != NULL && strstr(body, "line1") == NULL && strstr(body, "\"msg\"") == NULL,
          "free text msg is not uploaded");
    CHECK(strstr(body, "diag.snapshot") != NULL, "snapshot included");
    CHECK(count == 3, "line count includes snapshot");
    CHECK(now_t[0] != 0, "checkpoint timestamp generated");
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // Advance checkpoint: only lines newer than last_t are included.
    CHECK(WritePrivateProfileStringW(L"diag", L"last_t", L"2026-01-01T00:00:01.000Z", state) != 0,
          "seed checkpoint");
    body = NULL; len = 0; count = 0; now_t[0] = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "build body after checkpoint");
    CHECK(body != NULL && strstr(body, "\"ev\":\"b\"") != NULL, "newer event included");
    CHECK(body != NULL && strstr(body, "\"ev\":\"a\"") == NULL, "older event excluded");
    CHECK(count == 2, "incremental line count includes snapshot");
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // Empty/whitespace checkpoint behaves like first upload.
    WritePrivateProfileStringW(L"diag", L"last_t", L"", state);
    body = NULL; len = 0; count = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "build body empty checkpoint");
    CHECK(count == 3, "empty checkpoint includes all valid lines");
    if (body) HeapFree(GetProcessHeap(), 0, body);
}

static void test_upload_checkpoint_and_feedback(const wchar_t* root) {
    wchar_t dir[MAX_PATH], logfile[MAX_PATH], state[MAX_PATH];
    case_dir(root, L"upload", dir, MAX_PATH);
    StringCchPrintfW(logfile, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);
    write_log_lines(logfile,
        "{\"t\":\"2026-01-01T00:00:01.000Z\",\"ev\":\"a\",\"msg\":\"hello FAKE_WINDOW_TITLE\"}\n");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));

    // Success: 2xx advances checkpoint and updates status text.
    InterlockedExchange(&g_upload_status, 200);
    CHECK(diag_upload_now(&ctx, false) == true, "2xx upload succeeds");
    CHECK(g_upload_calls == 1, "one POST sent");
    CHECK(strstr(g_last_url, "/diag") != NULL, "posts to /diag");
    CHECK(strstr(g_last_headers, "X-JYB-Key: test-diag-key") != NULL, "key header sent");
    CHECK(strstr(g_last_headers, "X-JYB-Sid: testsid") != NULL, "sid header sent");
    CHECK(g_body_has_title == 0, "fake log title is filtered out of upload body");
    CHECK(strstr(g_last_body, "\"ev\":\"a\"") != NULL, "allowlisted event fields preserved");
    CHECK(strstr(g_last_body, "test-diag-key") == NULL, "auth key never appears in upload body");
    CHECK(text_contains(g_diag_text, L"已上传诊断包"), "success status text");
    wchar_t last_t[64] = { 0 };
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(last_t[0] != L'\0', "checkpoint advanced on success");

    // Failure: HTTP 500 does not advance checkpoint, sets failure text, no success text.
    wchar_t saved_t[64];
    StringCchCopyW(saved_t, 64, last_t);
    InterlockedExchange(&g_upload_status, 500);
    CHECK(diag_upload_now(&ctx, false) == false, "HTTP 500 upload fails");
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(wcscmp(last_t, saved_t) == 0, "checkpoint unchanged on HTTP failure");
    CHECK(text_contains(g_diag_text, L"HTTP 500") && !text_contains(g_diag_text, L"已上传"),
          "HTTP failure text without success");

    // Network failure: no checkpoint advance, failure text.
    InterlockedExchange(&g_upload_network_fail, 1);
    CHECK(diag_upload_now(&ctx, false) == false, "network failure upload fails");
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(wcscmp(last_t, saved_t) == 0, "checkpoint unchanged on network failure");
    CHECK(text_contains(g_diag_text, L"网络错误"), "network failure text");

    // Manual success and failure provide final feedback and never report success on failure.
    InterlockedExchange(&g_upload_network_fail, 0);
    InterlockedExchange(&g_upload_status, 200);
    g_diag_text[0] = 0; g_balloon_text[0] = 0; g_balloon_count = 0;
    CHECK(diag_upload_now(&ctx, true) == true, "manual success");
    CHECK(g_balloon_count == 1 && wcsstr(g_balloon_text, L"完成") != NULL, "manual success balloon");

    InterlockedExchange(&g_upload_network_fail, 1);
    g_diag_text[0] = 0; g_balloon_text[0] = 0; g_balloon_count = 0;
    CHECK(diag_upload_now(&ctx, true) == false, "manual network failure");
    CHECK(text_contains(g_diag_text, L"上传失败"), "manual network failure status text");
    CHECK(g_balloon_count == 1 && text_contains(g_balloon_text, L"失败"),
          "manual network failure balloons final failure");

    // Manual with telemetry disabled or endpoint missing must still give final feedback.
    InterlockedExchange(&g_upload_network_fail, 0);
    g_tel_mode = JYB_TEL_MODE_OFF;
    g_diag_text[0] = 0; g_balloon_text[0] = 0; g_balloon_count = 0;
    CHECK(diag_upload_now(&ctx, true) == false, "manual with telemetry off fails");
    CHECK(text_contains(g_diag_text, L"无法上传") || text_contains(g_diag_text, L"未启用") ||
          text_contains(g_diag_text, L"失败"), "telemetry off status text");
    CHECK(g_balloon_count == 1 && text_contains(g_balloon_text, L"失败"),
          "telemetry off manual failure balloon");

    g_tel_mode = 1;
    wchar_t old_url[512];
    StringCchCopyW(old_url, ARRAYSIZE(old_url), g_tel_url);
    g_tel_url[0] = 0;
    g_diag_text[0] = 0; g_balloon_text[0] = 0; g_balloon_count = 0;
    CHECK(diag_upload_now(&ctx, true) == false, "manual without URL fails");
    CHECK(g_diag_text[0] != 0 && g_balloon_count == 1 && text_contains(g_balloon_text, L"失败"),
          "missing endpoint manual failure feedback");
    StringCchCopyW(g_tel_url, ARRAYSIZE(g_tel_url), old_url);
}

static void test_worker_schedule(const wchar_t* root) {
    wchar_t dir[MAX_PATH];
    case_dir(root, L"schedule", dir, MAX_PATH);
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    ctx.diag_interval_min = 120;
    set_fake_tick(100000);
    reset_globals();
    InterlockedExchange(&g_upload_status, 200);

    diag_init(&ctx);
    // Wake worker so it evaluates the initial interval.
    SetEvent(g_diag_wake);
    Sleep(80);
    CHECK(g_upload_calls == 0, "no upload before interval due");

    // Interval 0 disables automatic upload even when time advances a lot.
    ctx.diag_interval_min = 0;
    add_fake_tick(60000);
    SetEvent(g_diag_wake);
    Sleep(80);
    add_fake_tick(10 * 60000);
    SetEvent(g_diag_wake);
    Sleep(80);
    CHECK(g_upload_calls == 0, "interval 0 disables automatic upload");

    // Set interval 5 -> reschedule once; no upload until due.
    ctx.diag_interval_min = 5;
    SetEvent(g_diag_wake);
    Sleep(80);
    add_fake_tick(1000);
    SetEvent(g_diag_wake);
    Sleep(80);
    CHECK(g_upload_calls == 0, "interval 5 schedules without immediate upload");

    // Advance past due: one automatic upload.
    add_fake_tick(5 * 60000 + 60000);
    SetEvent(g_diag_wake);
    CHECK(wait_uploads(1, 2000), "automatic upload occurs when due");
    // Wake again immediately: must not upload again before the next interval.
    Sleep(50);
    SetEvent(g_diag_wake);
    Sleep(120);
    CHECK(g_upload_calls == 1, "no duplicate upload in the same interval");

    // Turning interval back to 0 stops future automatic uploads.
    ctx.diag_interval_min = 0;
    SetEvent(g_diag_wake);
    Sleep(80);
    add_fake_tick(60 * 60000);
    SetEvent(g_diag_wake);
    Sleep(80);
    CHECK(g_upload_calls == 1, "interval 0 after schedule stops auto upload");
    diag_shutdown(&ctx);
}

static void test_worker_manual_trigger(const wchar_t* root) {
    wchar_t dir[MAX_PATH];
    case_dir(root, L"manual_worker", dir, MAX_PATH);
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    ctx.diag_interval_min = 0;
    set_fake_tick(500000);
    reset_globals();
    InterlockedExchange(&g_upload_status, 200);
    diag_init(&ctx);
    Sleep(50);
    CHECK(g_upload_calls == 0, "interval 0 worker idle");
    diag_trigger_now(&ctx);
    CHECK(wait_uploads(1, 2000), "manual trigger uploads once even with interval 0");
    Sleep(150);
    add_fake_tick(60 * 60000);
    SetEvent(g_diag_wake);
    Sleep(100);
    CHECK(g_upload_calls == 1, "manual trigger does not enable automatic uploads");
    diag_shutdown(&ctx);
}

static void test_sanitize_allowlist_and_sensitive_markers(const wchar_t* root) {
    wchar_t dir[MAX_PATH], logfile[MAX_PATH], state[MAX_PATH];
    case_dir(root, L"sanitize", dir, MAX_PATH);
    StringCchPrintfW(logfile, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);

    const char* part1 =
        "{\"t\":\"2026-02-01T00:01:00.000Z\",\"sid\":\"testsid\",\"ver\":\"1.2.1\","
        "\"os\":\"10.0.0\",\"arch\":\"x64\",\"comp\":\"H\",\"ev\":\"guard.job\","
        "\"lvl\":2,\"pid\":123,\"img\":\"demo.exe\",\"a\":7,\"b\":0,\"c\":0,"
        "\"msg\":\"中文敏感标记 FAKE_SECRET_CN\",\"extra\":\"SECRET_UNKNOWN\","
        "\"token\":\"FAKE_TOKEN_123\",\"nested\":{\"secret\":\"SECRET_NESTED\","
        "\"arr\":[1,{\"x\":\"SECRET_DEEP\"}]}}\n"
        "{\"t\":\"2026-02-01T00:02:00.000Z\",\"sid\":\"testsid\",\"ev\":\"update.check\","
        "\"msg\":\"\\u4E2D\\u6587 \\\"FAKE_TITLE_ESC\\\" \\\\ FAKE_ESC_BODY\"}\n"
        "{\"t\":\"2026-02-01T00:03:00.000Z\",\"sid\":\"testsid\",\"ev\":\"path.test\","
        "\"img\":\"C:\\\\Users\\\\fake\\\\secret.exe\","
        "\"path\":\"C:\\\\FAKE_SECRET_PATH\\\\file.txt\",\"a\":-1}\n"
        "{\"t\":\"2026-02-01T00:04:00.000Z\",\"ev\":\"bad\",\"msg\":\"FAKE_CORRUPT\"\n"
        "not json FAKE_RAW_SECRET\n"
        "{\"t\":\"2026-02-01T00:04:30.000Z\",\"ev\":\"bad.esc\",\"msg\":\"\\qFAKE_BAD_ESC\"}\n"
        "{\"t\":\"2026-02-01T00:05:00.000Z\",\"sid\":\"testsid\","
        "\"ev\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}\n"
        "{\"t\":\"2026-02-01T00:06:00.000Z\",\"sid\":\"testsid\",\"ev\":\"nested.test\","
        "\"msg\":{\"inner\":\"FAKE_NESTED_SECRET\"},\"lvl\":{\"x\":5}}\n";

    char longmsg[2400];
    memset(longmsg, 'x', sizeof(longmsg) - 1);
    longmsg[sizeof(longmsg) - 1] = 0;
    char longline[2600];
    snprintf(longline, sizeof(longline),
        "{\"t\":\"2026-02-01T00:07:00.000Z\",\"sid\":\"testsid\",\"ev\":\"long.msg\","
        "\"msg\":\"%sFAKE_OVERLONG_SECRET\"}\n", longmsg);
    /* One line that exceeds the 8192-byte input cap must be dropped entirely. */
    char extremes[9000];
    memset(extremes, 'y', sizeof(extremes) - 1);
    extremes[sizeof(extremes) - 1] = 0;
    char extraline[9100];
    snprintf(extraline, sizeof(extraline),
        "{\"t\":\"2026-02-01T00:08:00.000Z\",\"sid\":\"testsid\",\"ev\":\"too.long\","
        "\"msg\":\"FAKE_EXTREME_SECRET%s\"}\n", extremes);

    char content[16384];
    snprintf(content, sizeof(content), "%s%s%s", part1, longline, extraline);
    write_log_lines(logfile, content);

    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    char* body = NULL; DWORD len = 0, count = 0; char now_t[40] = { 0 };
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "sanitize build body succeeds");
    CHECK(body != NULL, "sanitize body allocated");
    if (body != NULL) {
        CHECK(strstr(body, "\"ev\":\"guard.job\"") != NULL, "valid event kept");
        CHECK(strstr(body, "\"lvl\":2") != NULL && strstr(body, "\"pid\":123") != NULL &&
              strstr(body, "\"img\":\"demo.exe\"") != NULL && strstr(body, "\"a\":7") != NULL,
              "numeric/img allowlisted fields kept");
        CHECK(strstr(body, "\"ev\":\"update.check\"") != NULL, "escaped msg line kept");
        CHECK(strstr(body, "\"ev\":\"path.test\"") != NULL && strstr(body, "\"a\":-1") != NULL,
              "negative number kept");
        CHECK(strstr(body, "\"ev\":\"nested.test\"") != NULL, "nested unknown fields line kept");
        CHECK(strstr(body, "\"ev\":\"long.msg\"") != NULL, "long msg line kept without msg");
        CHECK(strstr(body, "\"ev\":\"too.long\"") == NULL, "over 8192-byte line dropped");

        const char* forbidden[] = {
            "FAKE_SECRET_CN", "SECRET_UNKNOWN", "FAKE_TOKEN_123", "SECRET_NESTED",
            "SECRET_DEEP", "FAKE_TITLE_ESC", "FAKE_ESC_BODY", "FAKE_CORRUPT",
            "FAKE_RAW_SECRET", "FAKE_BAD_ESC", "FAKE_NESTED_SECRET", "FAKE_SECRET_PATH",
            "FAKE_OVERLONG_SECRET", "FAKE_EXTREME_SECRET", "secret.exe",
            "\"msg\"", "\"token\"", "\"path\"", "\"nested\"", "\"extra\"",
            "C:\\\\Users", "中文敏感标记"
        };
        for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
            CHECK(strstr(body, forbidden[i]) == NULL, forbidden[i]);
        }
        CHECK(strstr(body, "test-diag-key") == NULL, "auth key absent from body");
        CHECK(count == 6, "only valid lines plus snapshot counted");
    }
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // Failure must not advance the checkpoint; success advances past filtered
    // and malformed lines so they are not retried forever.
    InterlockedExchange(&g_upload_status, 500);
    CHECK(diag_upload_now(&ctx, false) == false, "sanitized upload 500 fails");
    wchar_t last_t[64] = { 0 };
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(last_t[0] == L'\0', "checkpoint unchanged on failed sanitized upload");
    CHECK(strstr(g_last_body, "FAKE_SECRET_CN") == NULL && strstr(g_last_body, "FAKE_WINDOW_TITLE") == NULL,
          "uploaded failure attempt body contains no sensitive markers");

    InterlockedExchange(&g_upload_status, 200);
    CHECK(diag_upload_now(&ctx, false) == true, "sanitized upload 200 succeeds");
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(last_t[0] != L'\0', "checkpoint advances on sanitized upload success");
    CHECK(strstr(g_last_body, "FAKE_SECRET_CN") == NULL && strstr(g_last_body, "FAKE_NESTED_SECRET") == NULL &&
          strstr(g_last_body, "FAKE_OVERLONG_SECRET") == NULL, "successful upload body contains no sensitive markers");
    CHECK(strstr(g_last_body, "\"ev\":\"guard.job\"") != NULL, "successful upload keeps troubleshooting fields");

    body = NULL; len = 0; count = 0; now_t[0] = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)),
          "rebuild after successful checkpoint");
    CHECK(count == 1 && strstr(body, "\"ev\":\"guard.job\"") == NULL,
          "filtered/malformed lines are not retried after success");
    if (body) HeapFree(GetProcessHeap(), 0, body);
}

static bool append_line_file(const wchar_t* path, const char* line, DWORD len, bool reset) {
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            reset ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, line, len, &written, NULL);
    CloseHandle(h);
    return ok != FALSE && written == len;
}

static DWORD generate_bulk_log(const wchar_t* path, DWORD target_bytes, bool reset,
                               DWORD* out_lines) {
    DWORD total = 0, lines = 0;
    char line[512];
    // Keep byte-exact JSONL and whole records, without reopening the file per row.
    FILE* stream = _wfopen(path, reset ? L"wb" : L"ab");
    if (!stream) return 0;
    for (DWORD i = 0;; i++) {
        const char* ev = (i == 0) ? "bulk.first" : "bulk.fill";
        int n = snprintf(line, sizeof(line),
            "{\"t\":\"2026-03-01T00:00:00.000Z\",\"sid\":\"testsid\",\"ver\":\"1.2.1\","
            "\"os\":\"10.0.0\",\"arch\":\"x64\",\"comp\":\"H\",\"ev\":\"%s\","
            "\"lvl\":2,\"pid\":123,\"img\":\"demo.exe\",\"a\":%lu,\"b\":0,\"c\":0,"
            "\"msg\":\"FAKE_BULK_SECRET_%lu\"}\n", ev, (unsigned long)i, (unsigned long)i);
        if (n <= 0 || n >= (int)sizeof(line) ||
            fwrite(line, 1, (size_t)n, stream) != (size_t)n) {
            fclose(stream);
            return 0;
        }
        total += (DWORD)n;
        lines++;
        if (total >= target_bytes) break;
    }
    if (fclose(stream) != 0) return 0;
    if (out_lines) *out_lines = lines;
    return total;
}

static DWORD append_final_lines(const wchar_t* path, DWORD count) {
    char line[512];
    DWORD total = 0;
    for (DWORD i = 0; i < count; i++) {
        const char* ev = (i == 0) ? "newest.first" : (i + 1 == count ? "newest.last" : "newest.fill");
        int n = snprintf(line, sizeof(line),
            "{\"t\":\"2026-03-01T01:00:00.000Z\",\"sid\":\"testsid\",\"ver\":\"1.2.1\","
            "\"os\":\"10.0.0\",\"arch\":\"x64\",\"comp\":\"H\",\"ev\":\"%s\","
            "\"lvl\":2,\"pid\":123,\"img\":\"demo.exe\",\"a\":%lu,\"b\":0,\"c\":0,"
            "\"msg\":\"FAKE_NEWEST_SECRET_%lu\"}\n", ev, (unsigned long)i, (unsigned long)i);
        if (n <= 0 || n >= (int)sizeof(line)) return 0;
        if (!append_line_file(path, line, (DWORD)n, false)) return 0;
        total += (DWORD)n;
    }
    return total;
}

static bool body_has_complete_json_lines(const char* body, DWORD len, DWORD* out_count) {
    DWORD pos = 0, count = 0;
    if (body == NULL || len == 0 || body[len - 1] != '\n') return false;
    while (pos < len) {
        const char* nl = (const char*)memchr(body + pos, '\n', len - pos);
        if (nl == NULL) return false;
        DWORD line_len = (DWORD)(nl - (body + pos));
        if (line_len < 2 || body[pos] != '{' || nl[-1] != '}') return false;
        /* No embedded NUL or control newline inside a line. */
        if ((DWORD)strlen(body + pos) < line_len) return false;
        count++;
        pos += line_len + 1;
    }
    if (out_count) *out_count = count;
    return pos == len;
}

static bool last_body_line_has(const char* body, const char* needle) {
    size_t n = strlen(body);
    if (n == 0 || body[n - 1] != '\n') return false;
    const char* end = body + n - 1;
    const char* p = end;
    while (p > body && p[-1] != '\n') p--;
    size_t line_len = (size_t)(end - p);
    if (line_len == 0 || line_len >= 1024) return false;
    char line[1024];
    memcpy(line, p, line_len);
    line[line_len] = '\0';
    return strstr(line, needle) != NULL;
}

static void test_diag_size_boundaries(const wchar_t* root) {
    const DWORD kBodyCap = 512u * 1024u;

    // 1) Below 512 KiB: every valid line fits, exact count and last record kept.
    wchar_t dir[MAX_PATH], logfile[MAX_PATH], state[MAX_PATH];
    case_dir(root, L"bulk_under", dir, MAX_PATH);
    StringCchPrintfW(logfile, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);
    DWORD lines_under = 0, bytes_under = generate_bulk_log(logfile, 480u * 1024u, true, &lines_under);
    CHECK(bytes_under > 0 && lines_under > 0, "generate below-512KiB log");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    char* body = NULL; DWORD len = 0, count = 0; char now_t[40] = { 0 };
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "under-512KiB build succeeds");
    CHECK(body != NULL, "bulk build returns a body");
    if (body) {
        DWORD actual = 0;
        CHECK(len <= kBodyCap, "under-512KiB body within cap");
        CHECK(body_has_complete_json_lines(body, len, &actual), "under-512KiB body has complete JSON lines");
        CHECK(actual == count, "under-512KiB out_lines equals actual body line count");
        CHECK(count == lines_under + 1, "under-512KiB includes all log lines plus snapshot");
        CHECK(strstr(body, "\"ev\":\"bulk.first\"") != NULL, "under-512KiB first record kept");
        char under_tail[64];
        snprintf(under_tail, sizeof(under_tail), "\"a\":%lu,", (unsigned long)(lines_under - 1));
        CHECK(last_body_line_has(body, "\"ev\":\"bulk.fill\"") &&
              last_body_line_has(body, under_tail),
              "under-512KiB newest valid record is the final line");
        CHECK(strstr(body, "FAKE_BULK_SECRET") == NULL, "under-512KiB sensitive markers filtered");
        CHECK(strstr(body, "\"msg\"") == NULL, "under-512KiB msg field absent");
    }
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // 2) Above 512 KiB: body stays capped to whole lines; out_lines must count
    //    only the lines actually in the body and the newest line must remain last.
    case_dir(root, L"bulk_over", dir, MAX_PATH);
    StringCchPrintfW(logfile, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);
    DWORD lines_over = 0, bytes_over = generate_bulk_log(logfile, 600u * 1024u, true, &lines_over);
    CHECK(bytes_over > kBodyCap && lines_over > 0, "generate above-512KiB log");
    DWORD last_idx = lines_over - 1;
    /* Mark the newest record with a distinct standard event name. */
    DWORD newest_line_len = 0;
    {
        char line[512];
        int n = snprintf(line, sizeof(line),
            "{\"t\":\"2026-03-01T00:00:01.000Z\",\"sid\":\"testsid\",\"ver\":\"1.2.1\","
            "\"os\":\"10.0.0\",\"arch\":\"x64\",\"comp\":\"H\",\"ev\":\"bulk.last\","
            "\"lvl\":2,\"pid\":123,\"img\":\"demo.exe\",\"a\":%lu,\"b\":0,\"c\":0,"
            "\"msg\":\"FAKE_BULK_LAST_SECRET\"}\n", (unsigned long)last_idx);
        newest_line_len = (DWORD)n;
        CHECK(append_line_file(logfile, line, newest_line_len, false), "append newest bulk record");
    }
    body = NULL; len = 0; count = 0; now_t[0] = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "over-512KiB build succeeds");
    CHECK(body != NULL, "bulk build returns a body");
    if (body) {
        DWORD actual = 0;
        CHECK(len <= kBodyCap, "over-512KiB body within cap");
        CHECK(body_has_complete_json_lines(body, len, &actual), "over-512KiB body has complete JSON lines only");
        CHECK(actual == count, "over-512KiB out_lines equals actual body line count");
        CHECK(count < lines_over + 2, "over-512KiB count excludes cropped lines");
        CHECK(strstr(body, "\"ev\":\"bulk.first\"") == NULL, "over-512KiB oldest line cropped");
        CHECK(strstr(body, "\"ev\":\"bulk.last\"") != NULL, "over-512KiB newest valid record retained");
        CHECK(strstr(body, "FAKE_BULK_SECRET") == NULL && strstr(body, "FAKE_BULK_LAST_SECRET") == NULL,
              "over-512KiB sensitive markers filtered");
        char tail_check[96];
        snprintf(tail_check, sizeof(tail_check), "\"a\":%lu,\"b\":0,\"c\":0}", (unsigned long)last_idx);
        CHECK(last_body_line_has(body, "\"ev\":\"bulk.last\"") &&
              last_body_line_has(body, tail_check), "over-512KiB newest record is the tail line");
        size_t blen = strlen(body);
        CHECK(blen > 0 && body[blen - 1] == '\n', "over-512KiB body ends with newline");
    }
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // 3) Above 4 MiB collection cap: newest records from the newest rotated file
    //    must survive; oldest lines are trimmed; out_lines matches body exactly.
    case_dir(root, L"bulk_4m", dir, MAX_PATH);
    wchar_t old_log[MAX_PATH], new_log[MAX_PATH];
    StringCchPrintfW(old_log, MAX_PATH, L"%s\\telemetry.3.jsonl", g_logdir);
    StringCchPrintfW(new_log, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    state_ini_path(state, MAX_PATH);
    DWORD lines_old = 0, lines_new = 0;
    DWORD bytes_old = generate_bulk_log(old_log, 4u * 1024u * 1024u + 32u * 1024u, true, &lines_old);
    CHECK(bytes_old > 4u * 1024u * 1024u && bytes_old <= 4u * 1024u * 1024u + 64u * 1024u,
          "generate just-above-4MiB old log");
    lines_new = 40;
    DWORD bytes_new = append_final_lines(new_log, lines_new);
    CHECK(bytes_new > 0, "append newest rotated log");
    body = NULL; len = 0; count = 0; now_t[0] = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "4MiB-boundary build succeeds");
    CHECK(body != NULL, "bulk build returns a body");
    if (body) {
        DWORD actual = 0;
        CHECK(len <= kBodyCap, "4MiB-boundary body within 512KiB cap");
        CHECK(body_has_complete_json_lines(body, len, &actual), "4MiB-boundary body has complete JSON lines");
        CHECK(actual == count, "4MiB-boundary out_lines equals actual body line count");
        CHECK(strstr(body, "\"ev\":\"newest.first\"") != NULL && strstr(body, "\"ev\":\"newest.last\"") != NULL,
              "4MiB-boundary newest log records retained");
        CHECK(strstr(body, "\"ev\":\"bulk.fill\"") != NULL, "4MiB-boundary latest old-file records retained");
        CHECK(strstr(body, "\"ev\":\"bulk.first\"") == NULL, "4MiB-boundary oldest bulk line trimmed");
        CHECK(strstr(body, "FAKE_BULK_SECRET") == NULL && strstr(body, "FAKE_NEWEST_SECRET") == NULL,
              "4MiB-boundary sensitive markers filtered");
        char last_record[128];
        snprintf(last_record, sizeof(last_record),
                 "\"ev\":\"newest.last\",\"lvl\":2,\"pid\":123,\"img\":\"demo.exe\",\"a\":%lu,\"b\":0,\"c\":0}",
                 (unsigned long)(lines_new - 1));
        CHECK(last_body_line_has(body, "\"ev\":\"newest.last\"") &&
              last_body_line_has(body, last_record),
              "4MiB-boundary newest valid record is the final line");
    }
    if (body) HeapFree(GetProcessHeap(), 0, body);

    // Failure must not advance checkpoint; success advances so the large batch is
    // not retried forever.
    InterlockedExchange(&g_upload_status, 500);
    CHECK(diag_upload_now(&ctx, false) == false, "large batch HTTP 500 fails");
    wchar_t last_t[64] = { 0 };
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(last_t[0] == L'\0', "large batch failure does not advance checkpoint");
    InterlockedExchange(&g_upload_status, 200);
    CHECK(diag_upload_now(&ctx, false) == true, "large batch HTTP 200 succeeds");
    GetPrivateProfileStringW(L"diag", L"last_t", L"", last_t, 64, state);
    CHECK(last_t[0] != L'\0', "large batch success advances checkpoint");
    CHECK(g_last_body_len <= kBodyCap && g_last_body_len > 0, "uploaded large batch respects body cap");
    body = NULL; len = 0; count = 0; now_t[0] = 0;
    CHECK(diag_build_body(&ctx, &body, &len, &count, now_t, sizeof(now_t)), "rebuild after large batch checkpoint");
    CHECK(count == 1, "large batch records not retried after success");
    if (body) HeapFree(GetProcessHeap(), 0, body);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    wchar_t root[MAX_PATH];
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(root, MAX_PATH, L"%sjyb_test_diag_%lu_%lu", tmp,
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount64());
    StringCchCopyW(g_root, MAX_PATH, root);
    make_dir(root);

    test_build_body_incremental(root);
    test_upload_checkpoint_and_feedback(root);
    test_sanitize_allowlist_and_sensitive_markers(root);
    test_diag_size_boundaries(root);
    test_worker_schedule(root);
    test_worker_manual_trigger(root);

    remove_tree(root);
    printf("test_diag: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
