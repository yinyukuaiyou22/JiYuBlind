// Regression tests for update.c with a simulated update service and an isolated
// test signing key (production update_keys.h is untouched).
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "update.c"
#include "test_update_vectors.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- test doubles for net_http / notify / telemetry ----------------------
static wchar_t g_update_text[200];
static wchar_t g_notice_text[240];
static wchar_t g_balloon_text[320];
static int g_balloon_count = 0;
static int g_tel_events = 0;
static int g_check_calls = 0;
static int g_download_calls = 0;
static wchar_t g_check_url[1024];
static wchar_t g_download_url[1024];
static wchar_t g_last_headers[512];

struct net_reply {
    bool ok;
    DWORD status;
    const char* body;
    const char* sig;
    DWORD err;
};
static struct net_reply g_check_reply;
static struct net_reply g_download_reply;

void jyb_http_resp_free(struct jyb_http_resp* r) {
    if (r != NULL && r->body != NULL) {
        HeapFree(GetProcessHeap(), 0, r->body);
        r->body = NULL;
    }
}

static void fill_reply(const struct net_reply* src, struct jyb_http_resp* out) {
    ZeroMemory(out, sizeof(*out));
    if (!src->ok) return;
    out->status = src->status;
    if (src->sig != NULL) StringCchCopyA(out->sig, sizeof(out->sig), src->sig);
    if (src->body != NULL) {
        size_t n = strlen(src->body);
        char* buf = (char*)HeapAlloc(GetProcessHeap(), 0, n + 1);
        if (buf != NULL) {
            memcpy(buf, src->body, n + 1);
            out->body = buf;
            out->body_len = (DWORD)n;
        }
    }
}

bool jyb_http_get(const wchar_t* url, const wchar_t* headers, DWORD timeout_ms,
                  DWORD max_body, struct jyb_http_resp* out, DWORD* out_err) {
    (void)timeout_ms; (void)max_body;
    if (headers != NULL) StringCchCopyW(g_last_headers, ARRAYSIZE(g_last_headers), headers);
    bool is_download = url != NULL && wcsstr(url, L"/update/download") != NULL;
    if (url != NULL) {
        if (is_download) StringCchCopyW(g_download_url, ARRAYSIZE(g_download_url), url);
        else StringCchCopyW(g_check_url, ARRAYSIZE(g_check_url), url);
    }
    const struct net_reply* src = is_download ? &g_download_reply : &g_check_reply;
    if (is_download) g_download_calls++; else g_check_calls++;
    if (!src->ok) {
        if (out_err != NULL) *out_err = src->err;
        return false;
    }
    fill_reply(src, out);
    return true;
}

bool jyb_http_post(const wchar_t* url, const wchar_t* headers, const void* body,
                   DWORD body_len, DWORD timeout_ms, DWORD max_body,
                   struct jyb_http_resp* out, DWORD* out_err) {
    (void)url; (void)headers; (void)body; (void)body_len; (void)timeout_ms;
    (void)max_body; (void)out; (void)out_err;
    return false;
}

bool jyb_http_request(const wchar_t* method, const wchar_t* url, const wchar_t* headers,
                      const void* body, DWORD body_len, DWORD timeout_ms, DWORD max_body,
                      struct jyb_http_resp* out, DWORD* out_err) {
    (void)method; (void)url; (void)headers; (void)body; (void)body_len; (void)timeout_ms;
    (void)max_body; (void)out; (void)out_err;
    return false;
}

void notify_set_update_text(const wchar_t* text) {
    if (text) StringCchCopyW(g_update_text, ARRAYSIZE(g_update_text), text);
    else g_update_text[0] = 0;
}

void notify_set_diag_text(const wchar_t* text) { (void)text; }
void notify_set_notice_text(const wchar_t* text) {
    if (text) StringCchCopyW(g_notice_text, ARRAYSIZE(g_notice_text), text);
    else g_notice_text[0] = 0;
}

void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)flags;
    g_balloon_count++;
    if (text) StringCchCopyW(g_balloon_text, ARRAYSIZE(g_balloon_text), text);
    else g_balloon_text[0] = 0;
}

void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)text; (void)flags;
}

void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    (void)level; (void)ev; (void)img; (void)msg; (void)a; (void)b; (void)c;
    g_tel_events++;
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

static void reset_globals(void) {
    g_update_text[0] = 0;
    g_notice_text[0] = 0;
    g_balloon_text[0] = 0;
    g_balloon_count = 0;
    g_tel_events = 0;
    g_check_calls = 0;
    g_download_calls = 0;
    g_check_url[0] = 0;
    g_download_url[0] = 0;
    g_last_headers[0] = 0;
    ZeroMemory(&g_check_reply, sizeof(g_check_reply));
    ZeroMemory(&g_download_reply, sizeof(g_download_reply));
}

static void set_reply(struct net_reply* r, bool ok, DWORD status, const char* body,
                      const char* sig, DWORD err) {
    r->ok = ok; r->status = status; r->body = body; r->sig = sig; r->err = err;
}

static void init_ctx(struct context* ctx) {
    ZeroMemory(ctx, sizeof(*ctx));
    ctx->update_enabled = 1;
    StringCchCopyW(ctx->update_url, ARRAYSIZE(ctx->update_url), L"http://127.0.0.1:9");
    StringCchCopyW(ctx->update_key, ARRAYSIZE(ctx->update_key), L"test-update-key");
    StringCchCopyW(ctx->update_channel, ARRAYSIZE(ctx->update_channel), L"friends");
    ctx->update_check_interval_min = 360;
}

static void case_dir(const wchar_t* root, const wchar_t* name, wchar_t* out, size_t cap) {
    StringCchPrintfW(out, cap, L"%s\\%s", root, name);
    remove_tree(out);
    make_dir(out);
    SetEnvironmentVariableW(L"LOCALAPPDATA", out);
    SetEnvironmentVariableW(L"JYB_UPDATE_URL", NULL);
    SetEnvironmentVariableW(L"JYB_UPDATE_KEY", NULL);
    reset_globals();
}

static void paths_in_case(wchar_t* updates_dir, wchar_t* pending_ini, wchar_t* applied_ini) {
    wchar_t base[MAX_PATH] = { 0 };
    wchar_t tmp_updates[MAX_PATH] = { 0 };
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    StringCchPrintfW(tmp_updates, MAX_PATH, L"%s\\JiYuBlind\\updates", base);
    if (updates_dir) StringCchCopyW(updates_dir, MAX_PATH, tmp_updates);
    if (pending_ini) StringCchPrintfW(pending_ini, MAX_PATH, L"%s\\pending.ini", tmp_updates);
    if (applied_ini) StringCchPrintfW(applied_ini, MAX_PATH, L"%s\\applied.ini", tmp_updates);
}

static bool file_exists_w(const wchar_t* p) {
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static bool text_contains(const wchar_t* hay, const wchar_t* needle) {
    return hay != NULL && wcsstr(hay, needle) != NULL;
}

static const char* kArch = (sizeof(void*) == 8) ? "x64" : "x86";

// ---- tests --------------------------------------------------------------
static void test_no_update(const wchar_t* root) {
    wchar_t dir[MAX_PATH], pending[MAX_PATH];
    case_dir(root, L"no_update_204", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    struct context ctx; init_ctx(&ctx);
    set_reply(&g_check_reply, true, 204, NULL, NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(g_check_calls == 1, "204 performs one check");
    CHECK(wcscmp(g_update_text, L"当前已是最新版本（服务端暂无发布包）") == 0, "204 final text");
    CHECK(!file_exists_w(pending), "204 does not stage update");

    case_dir(root, L"no_update_current", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_CURRENT_BODY, TEST_MANIFEST_CURRENT_SIG, 0);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"当前已是最新版本 v" JYB_VERSION_WSTR) == 0, "same version final text");
    CHECK(g_download_calls == 0 && !file_exists_w(pending), "same version downloads nothing");
}

static void test_available_update(const wchar_t* root) {
    wchar_t dir[MAX_PATH], updates[MAX_PATH], pending[MAX_PATH];
    case_dir(root, L"available", dir, MAX_PATH);
    paths_in_case(updates, pending, NULL);
    struct context ctx; init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_AVAIL_BODY, TEST_MANIFEST_AVAIL_SIG, 0);
    set_reply(&g_download_reply, true, 200, TEST_EXE_STR, NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(g_check_calls == 1, "check called once");
    CHECK(g_download_calls == 1, "download called once");
    CHECK(text_contains(g_check_url, L"/update/check?channel=friends&arch=") &&
          text_contains(g_check_url, L"&version=" JYB_VERSION_WSTR) &&
          text_contains(g_check_url, (sizeof(void*) == 8) ? L"arch=x64" : L"arch=x86"),
          "check URL includes channel/arch/version");
    CHECK(text_contains(g_last_headers, L"X-JYB-Update-Key: test-update-key"), "update key header sent");
    CHECK(text_contains(g_download_url, L"/update/download?channel=friends&arch=") &&
          text_contains(g_download_url, L"&version=" TEST_NEXT_VERSION),
          "download URL includes channel/arch/version");
    CHECK(wcsstr(g_update_text, L"发现新版本 v" TEST_NEXT_VERSION) != NULL, "available update final text");
    CHECK(g_balloon_count >= 1 && wcsstr(g_balloon_text, L"发现新版本 v" TEST_NEXT_VERSION) != NULL,
          "available update balloons final result");
    CHECK(wcscmp(g_notice_text, L"测试公告 v" TEST_NEXT_VERSION) == 0, "raw UTF-8 notice preserved");
    CHECK(file_exists_w(pending), "pending.ini written");
    wchar_t ver[32] = { 0 }, sha[80] = { 0 }, path[1024] = { 0 };
    GetPrivateProfileStringW(L"update", L"version", L"", ver, 32, pending);
    GetPrivateProfileStringW(L"update", L"sha256", L"", sha, 80, pending);
    GetPrivateProfileStringW(L"update", L"path", L"", path, 1024, pending);
    int sz = GetPrivateProfileIntW(L"update", L"size", -1, pending);
    CHECK(wcscmp(ver, TEST_NEXT_VERSION) == 0, "pending version");
    wchar_t expected_sha[80] = { 0 };
    MultiByteToWideChar(CP_UTF8, 0, TEST_EXE_SHA, -1, expected_sha, 80);
    CHECK(_wcsicmp(sha, expected_sha) == 0, "pending sha256");
    CHECK(sz == (int)TEST_EXE_SIZE, "pending size");
    CHECK(file_exists_w(path), "downloaded exe exists");
    char* buf = NULL; DWORD len = 0;
    CHECK(read_file_all(path, UPDATE_MAX_EXE, &buf, &len), "read downloaded exe");
    CHECK(len == TEST_EXE_SIZE && memcmp(buf, TEST_EXE_STR, len) == 0, "downloaded exe matches");
    if (buf) HeapFree(GetProcessHeap(), 0, buf);

    // A second check for the same already-staged version must not re-download.
    int downloads_before = g_download_calls;
    g_balloon_count = 0;
    update_check_and_download(&ctx, true);
    CHECK(g_download_calls == downloads_before, "already staged version not downloaded again");
    CHECK(wcsstr(g_update_text, L"发现新版本 v" TEST_NEXT_VERSION) != NULL, "staged final text");
}

static void test_rejections(const wchar_t* root) {
    wchar_t dir[MAX_PATH], pending[MAX_PATH];
    struct context ctx;

    // Invalid signature
    case_dir(root, L"bad_sig", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_AVAIL_BODY, TEST_BAD_SIG, 0);
    set_reply(&g_download_reply, true, 200, TEST_EXE_STR, NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"更新清单签名无效，已拒绝") == 0, "invalid signature rejected");
    CHECK(g_download_calls == 0 && !file_exists_w(pending), "invalid signature never downloads/stages");

    // Server rejection
    case_dir(root, L"server_reject", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 503, NULL, NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"检查更新失败（服务端返回异常）") == 0, "server rejection final text");
    CHECK(!file_exists_w(pending), "server rejection stages nothing");

    // Offline / timeout
    case_dir(root, L"offline", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, false, 0, NULL, NULL, 12002);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"检查更新失败（网络/服务错误 12002）") == 0, "timeout final text");
    CHECK(!file_exists_w(pending), "timeout stages nothing");

    // Internal OOM is distinguished from network/service errors.
    case_dir(root, L"oom", dir, MAX_PATH);
    paths_in_case(NULL, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, false, 0, NULL, NULL, 14);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"检查更新失败（内部错误 14）") == 0, "internal error text");
    CHECK(!file_exists_w(pending), "oom stages nothing");

    // Missing fields / wrong channel / wrong arch / bad size / bad sha
    struct { const wchar_t* name; const char* body; const char* sig; const wchar_t* text; const char* label; } fields[] = {
        { L"missing", TEST_MANIFEST_MISSING_BODY, TEST_MANIFEST_MISSING_SIG,
          L"更新清单缺少必要字段，已拒绝", "missing manifest fields rejected" },
        { L"wrong_channel", TEST_MANIFEST_WRONG_CHANNEL_BODY, TEST_MANIFEST_WRONG_CHANNEL_SIG,
          L"更新清单通道/架构不匹配，已拒绝", "wrong channel rejected" },
        { L"wrong_arch", TEST_MANIFEST_WRONG_ARCH_BODY, TEST_MANIFEST_WRONG_ARCH_SIG,
          L"更新清单通道/架构不匹配，已拒绝", "wrong arch rejected" },
        { L"bad_size", TEST_MANIFEST_BAD_SIZE_BODY, TEST_MANIFEST_BAD_SIZE_SIG,
          L"更新清单大小/哈希无效，已拒绝", "bad size rejected" },
        { L"bad_sha", TEST_MANIFEST_BAD_SHA_BODY, TEST_MANIFEST_BAD_SHA_SIG,
          L"更新清单大小/哈希无效，已拒绝", "bad sha rejected" },
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        case_dir(root, fields[i].name, dir, MAX_PATH);
        paths_in_case(NULL, pending, NULL);
        init_ctx(&ctx);
        set_reply(&g_check_reply, true, 200, fields[i].body, fields[i].sig, 0);
        set_reply(&g_download_reply, true, 200, TEST_EXE_STR, NULL, 0);
        update_check_and_download(&ctx, true);
        CHECK(wcscmp(g_update_text, fields[i].text) == 0, fields[i].label);
        CHECK(g_download_calls == 0 && !file_exists_w(pending), "rejected manifest never downloads");
    }
}

static void test_download_failures(const wchar_t* root) {
    wchar_t dir[MAX_PATH], pending[MAX_PATH], updates[MAX_PATH];
    struct context ctx;

    // Network failure while downloading
    case_dir(root, L"dl_fail", dir, MAX_PATH);
    paths_in_case(updates, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_AVAIL_BODY, TEST_MANIFEST_AVAIL_SIG, 0);
    set_reply(&g_download_reply, false, 0, NULL, NULL, 12002);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"新版本下载失败，将在稍后重试") == 0, "download network failure text");
    CHECK(!file_exists_w(pending), "download network failure stages nothing");

    // Hash/size mismatch in downloaded bytes
    case_dir(root, L"dl_bad_hash", dir, MAX_PATH);
    paths_in_case(updates, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_AVAIL_BODY, TEST_MANIFEST_AVAIL_SIG, 0);
    set_reply(&g_download_reply, true, 200, "corrupted bytes", NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"下载的新版本校验失败，已丢弃") == 0, "bad download hash text");
    CHECK(!file_exists_w(pending), "bad download hash stages nothing");

    // HTTP error while downloading
    case_dir(root, L"dl_http500", dir, MAX_PATH);
    paths_in_case(updates, pending, NULL);
    init_ctx(&ctx);
    set_reply(&g_check_reply, true, 200, TEST_MANIFEST_AVAIL_BODY, TEST_MANIFEST_AVAIL_SIG, 0);
    set_reply(&g_download_reply, true, 500, TEST_EXE_STR, NULL, 0);
    update_check_and_download(&ctx, true);
    CHECK(wcscmp(g_update_text, L"下载的新版本校验失败，已丢弃") == 0, "download HTTP error text");
    CHECK(!file_exists_w(pending), "download HTTP error stages nothing");
}

static void test_manual_final_feedback(const wchar_t* root) {
    wchar_t dir[MAX_PATH];
    struct context ctx;
    case_dir(root, L"disabled", dir, MAX_PATH);
    init_ctx(&ctx);
    ctx.update_enabled = 0;
    update_check_and_download(&ctx, true);
    CHECK(g_update_text[0] != L'\0' && !text_contains(g_update_text, L"正在检查"),
          "disabled manual check has final text");
    CHECK(text_contains(g_update_text, L"更新已禁用"), "disabled manual check explains reason");

    // Trigger without a running worker must also not leave "正在检查更新…".
    reset_globals();
    g_update_text[0] = 0;
    update_trigger_check(&ctx);
    CHECK(text_contains(g_update_text, L"后台线程未启动"), "trigger without worker has final text");
}

static void test_pending_file_validation(const wchar_t* root) {
    wchar_t dir[MAX_PATH], updates[MAX_PATH], fake[MAX_PATH];
    case_dir(root, L"pending_verify", dir, MAX_PATH);
    paths_in_case(updates, NULL, NULL);
    make_dir(dir);
    wchar_t appdir[MAX_PATH]; StringCchPrintfW(appdir, MAX_PATH, L"%s\\JiYuBlind", dir);
    make_dir(appdir);
    make_dir(updates);
    StringCchPrintfW(fake, MAX_PATH, L"%s\\fake.exe", updates);
    bool ok = write_file_atomic(fake, TEST_EXE_STR, TEST_EXE_SIZE);
    CHECK(ok, "atomic write test helper works");
    CHECK(file_matches_sha(fake, TEST_EXE_SHA, TEST_EXE_SIZE), "matching sha accepted");
    CHECK(!file_matches_sha(fake, TEST_EXE_SHA, TEST_EXE_SIZE - 1), "size mismatch rejected");
    CHECK(!file_matches_sha(fake, "0000000000000000000000000000000000000000000000000000000000000000",
                            TEST_EXE_SIZE), "sha mismatch rejected");
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    wchar_t root[MAX_PATH];
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(root, MAX_PATH, L"%sjyb_test_update_%lu_%lu", tmp,
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount64());
    StringCchCopyW(g_root, MAX_PATH, root);
    make_dir(root);
    printf("test_update arch=%s\n", kArch);

    printf("-> no_update\n"); test_no_update(root);
    printf("-> available\n"); test_available_update(root);
    printf("-> rejections\n"); test_rejections(root);
    printf("-> download_failures\n"); test_download_failures(root);
    printf("-> manual_final_feedback\n"); test_manual_final_feedback(root);
    printf("-> pending_validation\n"); test_pending_file_validation(root);

    remove_tree(root);
    printf("test_update: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
