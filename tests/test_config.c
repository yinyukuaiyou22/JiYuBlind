// Regression tests for config.c (work item C).
// Compile this file directly with MSVC; it includes the production config.c so
// that GetModuleFileNameW / WritePrivateProfileStringW can be fault-injected
// without touching production sources.
#define _CRT_SECURE_NO_WARNINGS

#define GetModuleFileNameW test_GetModuleFileNameW
#define WritePrivateProfileStringW test_WritePrivateProfileStringW
#include "lilith_is_all_you_need.h"
#include "config.c"
#undef GetModuleFileNameW
#undef WritePrivateProfileStringW

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
static wchar_t g_exe_dir[MAX_PATH];
static wchar_t g_root[MAX_PATH];
static int g_wp_calls = 0;
static int g_wp_fail_call = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

DWORD WINAPI test_GetModuleFileNameW(HMODULE mod, LPWSTR buf, DWORD size) {
    (void)mod;
    wchar_t full[MAX_PATH];
    StringCchPrintfW(full, MAX_PATH, L"%s\\JiYuBlind.exe", g_exe_dir);
    StringCchCopyW(buf, size, full);
    return (DWORD)wcslen(buf);
}

typedef BOOL(WINAPI* WPStringFn)(LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR);
BOOL WINAPI test_WritePrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR str, LPCWSTR file) {
    static WPStringFn real_fn = NULL;
    if (real_fn == NULL) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        real_fn = (WPStringFn)(void*)GetProcAddress(k, "WritePrivateProfileStringW");
    }
    g_wp_calls++;
    if (g_wp_fail_call > 0 && g_wp_calls == g_wp_fail_call) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return real_fn(app, key, str, file);
}

static void reset_fault(void) {
    g_wp_calls = 0;
    g_wp_fail_call = 0;
}

static bool write_utf16_file(const wchar_t* path, const wchar_t* text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    unsigned char bom[2] = { 0xFF, 0xFE };
    BOOL ok = WriteFile(h, bom, 2, &written, NULL);
    if (ok) ok = WriteFile(h, text, (DWORD)(wcslen(text) * sizeof(wchar_t)), &written, NULL);
    CloseHandle(h);
    return ok != FALSE;
}

static bool read_all(const wchar_t* path, unsigned char** out, DWORD* out_len) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    if (h == INVALID_HANDLE_VALUE) return false;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 1024 * 1024) { CloseHandle(h); return false; }
    unsigned char* buf = (unsigned char*)malloc((size_t)sz.QuadPart + 1);
    DWORD got = 0;
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) {
        free(buf); CloseHandle(h); return false;
    }
    buf[got] = 0;
    CloseHandle(h);
    *out = buf; *out_len = got;
    return true;
}

static bool file_equals(const wchar_t* path, const unsigned char* data, DWORD len) {
    unsigned char* cur = NULL; DWORD cur_len = 0;
    if (!read_all(path, &cur, &cur_len)) return false;
    bool eq = (cur_len == len && memcmp(cur, data, len) == 0);
    free(cur);
    return eq;
}

static bool snapshot_file(const wchar_t* path, unsigned char** out, DWORD* out_len) {
    return read_all(path, out, out_len);
}

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

/* Every delete/cleanup in this test is confined to the unique directory the
   test itself created under %TEMP%; never touch the caller's working dir. */
static bool is_under_own_root(const wchar_t* path) {
    size_t n = wcslen(g_root);
    if (n == 0 || path == NULL) return false;
    return _wcsnicmp(path, g_root, n) == 0 && (path[n] == L'\\' || path[n] == L'\0');
}

static void safe_delete_file(const wchar_t* path) {
    if (!is_under_own_root(path)) return;
    DeleteFileW(path);
}

static void safe_remove_tree(const wchar_t* path) {
    if (!is_under_own_root(path)) return;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        DeleteFileW(path); /* never recurse through a link/junction */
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
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    safe_remove_tree(child);
                }
                else {
                    DeleteFileW(child);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(path);
    }
    else {
        DeleteFileW(path);
    }
}

static void path_in_case(wchar_t* out, size_t cap, const wchar_t* name);

static void set_case_dir(const wchar_t* root, const wchar_t* name) {
    StringCchPrintfW(g_exe_dir, MAX_PATH, L"%s\\%s", root, name);
    make_dir(g_exe_dir);
    wchar_t p[MAX_PATH];
    path_in_case(p, MAX_PATH, L"JiYuBlind.ini");
    safe_delete_file(p);
    path_in_case(p, MAX_PATH, L"NoMoreCapture.ini");
    safe_delete_file(p);
    path_in_case(p, MAX_PATH, L"JiYuBlind.ini.tmp");
    safe_delete_file(p);
    path_in_case(p, MAX_PATH, L"NoMoreCapture.ini.tmp");
    safe_delete_file(p);
}

static void path_in_case(wchar_t* out, size_t cap, const wchar_t* name) {
    StringCchPrintfW(out, cap, L"%s\\%s", g_exe_dir, name);
}

static bool ini_contains_text(const wchar_t* path, const wchar_t* needle) {
    unsigned char* raw = NULL; DWORD len = 0;
    if (!read_all(path, &raw, &len)) return false;
    bool found = false;
    // File is UTF-16LE (BOM) for our fixtures; also handle ANSI/UTF-8 fallback.
    if (len >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        wchar_t* w = (wchar_t*)(raw + 2);
        size_t n = (len - 2) / sizeof(wchar_t);
        wchar_t* copy = (wchar_t*)calloc(n + 1, sizeof(wchar_t));
        if (copy) {
            memcpy(copy, w, n * sizeof(wchar_t));
            found = wcsstr(copy, needle) != NULL;
            free(copy);
        }
    }
    else {
        char* s = (char*)malloc(len + 1);
        if (s) {
            memcpy(s, raw, len); s[len] = 0;
            char utf8[1024];
            WideCharToMultiByte(CP_UTF8, 0, needle, -1, utf8, sizeof(utf8), NULL, NULL);
            found = strstr(s, utf8) != NULL;
            free(s);
        }
    }
    free(raw);
    return found;
}

static void test_fresh_defaults(const wchar_t* root) {
    set_case_dir(root, L"fresh");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    CHECK(wcsstr(ctx.preferences_path, L"JiYuBlind.ini") != NULL, "fresh uses JiYuBlind.ini path");
    CHECK(ctx.autostart == 1, "fresh autostart default 1");
    CHECK(ctx.diag_interval_min == 120, "fresh diag default 120");
    CHECK(ctx.scale_percent == 100, "fresh scale default 100");
    CHECK(ctx.show_pause_notice == false, "fresh no pause notice");
    CHECK(ctx.last_armed == 0 && ctx.auto_restore == 0 && ctx.decoy.mode == 0, "fresh rules off");
    CHECK(ctx.guard.saved_exe_count == 0, "fresh no saved exe");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    CHECK(GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES, "fresh load does not create INI");
}

static void test_history_pause(const wchar_t* root) {
    set_case_dir(root, L"history");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    const wchar_t* text =
        L"[Config]\r\n"
        L"WhiteList=1\r\n"
        L"Transparent=0\r\n"
        L"BossKey=1\r\n"
        L"HotKeyVk=65\r\n"
        L"HotKeyMods=3\r\n"
        L"Scale=150\r\n"
        L"Background=C:\\fake\\bg.png\r\n"
        L"Mode=1\r\n"
        L"DecoyImage=C:\\fake\\decoy.png\r\n"
        L"AutoStart=0\r\n"
        L"[Guard]\r\n"
        L"PreventSleep=0\r\n"
        L"LastArmed=1\r\n"
        L"AutoRestore=1\r\n"
        L"GlobalMode=1\r\n"
        L"WhiteListExe=alpha.exe|beta.exe\r\n"
        L"[Telemetry]\r\n"
        L"Url=https://example.invalid/ingest\r\n"
        L"Key=test-key\r\n"
        L"Mode=2\r\n"
        L"DiagIntervalMin=30\r\n"
        L"[Update]\r\n"
        L"Url=https://example.invalid\r\n"
        L"Key=upd-key\r\n"
        L"Channel=friends\r\n"
        L"Enabled=0\r\n"
        L"CheckIntervalMin=120\r\n"
        L"[Unknown]\r\n"
        L"Keep=yes\r\n";
    CHECK(write_utf16_file(ini, text), "write history INI");
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(snapshot_file(ini, &before, &before_len), "snapshot history INI");

    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    CHECK(wcsstr(ctx.preferences_path, L"JiYuBlind.ini") != NULL, "history path");
    CHECK(ctx.last_armed == 0, "history last_armed cleared");
    CHECK(ctx.auto_restore == 0, "history auto_restore cleared");
    CHECK(ctx.decoy.mode == 0, "history decoy mode cleared");
    CHECK(ctx.show_pause_notice == true, "history pause notice shown");
    CHECK(ctx.guard.saved_exe_count == 2, "history saved exe parsed");
    CHECK(ctx.scale_percent == 150, "history scale loaded");
    CHECK(ctx.autostart == 0, "history autostart loaded");
    CHECK(ctx.diag_interval_min == 30, "history diag loaded");
    CHECK(ctx.telemetry_mode == 2, "history telemetry mode loaded");
    CHECK(ctx.update_enabled == 0, "history update enabled loaded");
    CHECK(file_equals(ini, before, before_len), "history load leaves disk untouched");

    // Mark notice seen and reload: no notice, rules still paused.
    test_WritePrivateProfileStringW(L"Guard", L"PauseNoticeSeen", L"1", ini);
    struct context ctx2; ZeroMemory(&ctx2, sizeof(ctx2));
    config_load(&ctx2);
    CHECK(ctx2.show_pause_notice == false, "PauseNoticeSeen suppresses notice");
    CHECK(ctx2.last_armed == 0 && ctx2.auto_restore == 0 && ctx2.decoy.mode == 0,
          "rules stay paused after notice seen");
    free(before);
}

static void test_legacy_name_only(const wchar_t* root) {
    set_case_dir(root, L"legacy_only");
    wchar_t old_ini[MAX_PATH], new_ini[MAX_PATH];
    path_in_case(old_ini, MAX_PATH, L"NoMoreCapture.ini");
    path_in_case(new_ini, MAX_PATH, L"JiYuBlind.ini");
    const wchar_t* text =
        L"[Config]\r\n"
        L"WhiteList=1\r\n"
        L"Scale=75\r\n"
        L"Background=C:\\old\\bg.png\r\n"
        L"AutoStart=1\r\n"
        L"Mode=1\r\n"
        L"[Guard]\r\n"
        L"LastArmed=1\r\n"
        L"AutoRestore=1\r\n"
        L"WhiteListExe=legacy.exe\r\n"
        L"[Telemetry]\r\n"
        L"Url=https://example.invalid/ingest\r\n"
        L"Key=legacy-key\r\n"
        L"Mode=1\r\n"
        L"DiagIntervalMin=45\r\n"
        L"[Update]\r\n"
        L"Url=https://example.invalid\r\n"
        L"Key=legacy-upd\r\n"
        L"Enabled=1\r\n"
        L"[Custom]\r\n"
        L"UnknownKey=keep-me\r\n";
    CHECK(write_utf16_file(old_ini, text), "write legacy INI");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    CHECK(wcsstr(ctx.preferences_path, L"NoMoreCapture.ini") != NULL, "legacy path selected");
    CHECK(ctx.scale_percent == 75 && ctx.diag_interval_min == 45, "legacy values loaded");
    CHECK(ctx.last_armed == 0 && ctx.auto_restore == 0 && ctx.decoy.mode == 0, "legacy rules paused");

    // Save preferences and guard state: both must stay on the legacy file.
    ctx.autostart = 0;
    ctx.diag_interval_min = 0;
    ctx.scale_percent = 200;
    StringCchCopyW(ctx.background_path, MAX_PATH, L"C:\\new\\bg.png");
    reset_fault();
    CHECK(config_save_preferences(&ctx) == true, "legacy preferences save succeeds");
    CHECK(GetFileAttributesW(new_ini) == INVALID_FILE_ATTRIBUTES, "no new INI created for legacy-only");
    CHECK(ini_contains_text(old_ini, L"UnknownKey=keep-me"), "legacy unknown key kept");
    CHECK(ini_contains_text(old_ini, L"WhiteListExe=legacy.exe"), "legacy rule kept");
    CHECK(ini_contains_text(old_ini, L"Key=legacy-upd"), "legacy update key kept");
    CHECK(ini_contains_text(old_ini, L"Scale=200"), "legacy scale updated");

    InitializeCriticalSection(&ctx.guard.lock);
    ctx.guard.saved_exe_count = 1;
    StringCchCopyW(ctx.guard.saved_exes[0], MAX_PATH, L"legacy2.exe");
    config_save_guard_state(&ctx);
    DeleteCriticalSection(&ctx.guard.lock);
    CHECK(ini_contains_text(old_ini, L"WhiteListExe=legacy2.exe"), "guard state writes legacy file");
    CHECK(GetFileAttributesW(new_ini) == INVALID_FILE_ATTRIBUTES, "guard state did not create new INI");
}

static void test_both_ini_prefer_new(const wchar_t* root) {
    set_case_dir(root, L"both");
    wchar_t old_ini[MAX_PATH], new_ini[MAX_PATH];
    path_in_case(old_ini, MAX_PATH, L"NoMoreCapture.ini");
    path_in_case(new_ini, MAX_PATH, L"JiYuBlind.ini");
    CHECK(write_utf16_file(old_ini,
        L"[Config]\r\nScale=50\r\nBackground=C:\\old.png\r\nAutoStart=1\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=10\r\n"), "write old INI");
    CHECK(write_utf16_file(new_ini,
        L"[Config]\r\nScale=150\r\nBackground=C:\\new.png\r\nAutoStart=0\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=60\r\n"), "write new INI");
    unsigned char* old_before = NULL; DWORD old_len = 0;
    CHECK(snapshot_file(old_ini, &old_before, &old_len), "snapshot old INI");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    CHECK(wcsstr(ctx.preferences_path, L"JiYuBlind.ini") != NULL, "new INI preferred");
    CHECK(ctx.scale_percent == 150 && ctx.diag_interval_min == 60 && ctx.autostart == 0,
          "new INI values loaded without merging old");
    ctx.scale_percent = 120;
    reset_fault();
    CHECK(config_save_preferences(&ctx) == true, "save to new INI succeeds");
    CHECK(file_equals(old_ini, old_before, old_len), "old INI untouched");
    CHECK(ini_contains_text(new_ini, L"Scale=120"), "new INI updated");
    free(old_before);
}

static void test_preserve_unknown_and_credentials(const wchar_t* root) {
    set_case_dir(root, L"preserve");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    const wchar_t* text =
        L"[Config]\r\n"
        L"WhiteList=0\r\n"
        L"Transparent=1\r\n"
        L"BossKey=1\r\n"
        L"HotKeyVk=66\r\n"
        L"HotKeyMods=2\r\n"
        L"Mode=1\r\n"
        L"DecoyImage=C:\\decoy.png\r\n"
        L"Scale=100\r\n"
        L"Background=\r\n"
        L"AutoStart=1\r\n"
        L"[Guard]\r\n"
        L"LastArmed=1\r\n"
        L"AutoRestore=1\r\n"
        L"GlobalMode=1\r\n"
        L"PreventSleep=1\r\n"
        L"WhiteListExe=a.exe|b.exe\r\n"
        L"[Telemetry]\r\n"
        L"Url=https://example.invalid/ingest\r\n"
        L"Key=tel-secret\r\n"
        L"Mode=2\r\n"
        L"DiagIntervalMin=120\r\n"
        L"[Update]\r\n"
        L"Url=https://example.invalid\r\n"
        L"Key=upd-secret\r\n"
        L"Channel=friends\r\n"
        L"Enabled=1\r\n"
        L"CheckIntervalMin=360\r\n"
        L"[Extra]\r\n"
        L"Alpha=1\r\n"
        L"Beta=two words\r\n";
    CHECK(write_utf16_file(ini, text), "write preserve INI");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    ctx.autostart = 0;
    ctx.diag_interval_min = 15;
    ctx.scale_percent = 1000;
    StringCchCopyW(ctx.background_path, MAX_PATH, L"C:\\bg.png");
    reset_fault();
    CHECK(config_save_preferences(&ctx) == true, "preserve save succeeds");
    CHECK(ini_contains_text(ini, L"WhiteList=0"), "legacy WhiteList kept");
    CHECK(ini_contains_text(ini, L"Mode=1"), "legacy Mode kept");
    CHECK(ini_contains_text(ini, L"DecoyImage=C:\\decoy.png"), "legacy DecoyImage kept");
    CHECK(ini_contains_text(ini, L"Key=tel-secret"), "telemetry key kept");
    CHECK(ini_contains_text(ini, L"Key=upd-secret"), "update key kept");
    CHECK(ini_contains_text(ini, L"WhiteListExe=a.exe|b.exe"), "saved exe list kept");
    CHECK(ini_contains_text(ini, L"Alpha=1") && ini_contains_text(ini, L"Beta=two words"),
          "unknown section/keys kept");
    CHECK(ini_contains_text(ini, L"AutoStart=0"), "autostart written");
    CHECK(ini_contains_text(ini, L"DiagIntervalMin=15"), "diag interval written");
    CHECK(ini_contains_text(ini, L"Scale=1000"), "scale written");
    CHECK(ini_contains_text(ini, L"Background=C:\\bg.png"), "background written");
    // Update/diag non-editable keys must be byte-for-byte unchanged in value.
    CHECK(ini_contains_text(ini, L"CheckIntervalMin=360"), "update interval kept");
    CHECK(ini_contains_text(ini, L"Enabled=1"), "update enabled kept");

    // Reload in the same process: the saved values must be visible immediately.
    struct context reload; ZeroMemory(&reload, sizeof(reload));
    config_load(&reload);
    CHECK(reload.autostart == 0, "reload sees saved AutoStart");
    CHECK(reload.diag_interval_min == 15, "reload sees saved DiagIntervalMin");
    CHECK(reload.scale_percent == 1000, "reload sees saved Scale");
    CHECK(wcscmp(reload.background_path, L"C:\\bg.png") == 0, "reload sees saved Background");
    CHECK(reload.last_armed == 0 && reload.auto_restore == 0 && reload.decoy.mode == 0,
          "reload keeps rules paused");
}

static void test_validation(const wchar_t* root) {
    set_case_dir(root, L"validate");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    CHECK(write_utf16_file(ini,
        L"[Config]\r\nScale=100\r\nBackground=C:\\ok.png\r\nAutoStart=1\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=120\r\n"), "write validate INI");
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(snapshot_file(ini, &before, &before_len), "snapshot validate INI");

    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    int bad_diag[] = { -1, 1, 4, 1441 };
    for (int i = 0; i < 4; i++) {
        ctx.diag_interval_min = bad_diag[i];
        reset_fault();
        CHECK(config_save_preferences(&ctx) == false, "invalid diag interval rejected");
        CHECK(file_equals(ini, before, before_len), "invalid diag leaves file unchanged");
    }
    ctx.diag_interval_min = 120;
    int bad_scale[] = { 0, 4, 1001, -5 };
    for (int i = 0; i < 4; i++) {
        ctx.scale_percent = bad_scale[i];
        reset_fault();
        CHECK(config_save_preferences(&ctx) == false, "invalid scale rejected");
        CHECK(file_equals(ini, before, before_len), "invalid scale leaves file unchanged");
    }
    ctx.scale_percent = 100;
    ctx.diag_interval_min = 5;
    ctx.scale_percent = 5;
    reset_fault();
    CHECK(config_save_preferences(&ctx) == true, "boundary 5/5 accepted");
    free(before);
}

static void test_readonly_and_partial_failure(const wchar_t* root) {
    set_case_dir(root, L"readonly");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    CHECK(write_utf16_file(ini,
        L"[Config]\r\nScale=100\r\nBackground=C:\\ok.png\r\nAutoStart=1\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=120\r\n"
        L"[Keep]\r\nK=V\r\n"), "write readonly INI");
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(snapshot_file(ini, &before, &before_len), "snapshot readonly INI");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    ctx.autostart = 0;
    ctx.diag_interval_min = 30;
    ctx.scale_percent = 200;
    StringCchCopyW(ctx.background_path, MAX_PATH, L"C:\\new.png");
    SetFileAttributesW(ini, FILE_ATTRIBUTE_READONLY);
    reset_fault();
    CHECK(config_save_preferences(&ctx) == false, "read-only save reports failure");
    CHECK(file_equals(ini, before, before_len), "read-only file unchanged");
    SetFileAttributesW(ini, FILE_ATTRIBUTE_NORMAL);

    // Simulate a write failure on the 2nd WritePrivateProfileStringW call.
    // A sequential save would leave the first key changed; a transactional save
    // must leave the original file untouched.
    ctx.autostart = 0;
    ctx.diag_interval_min = 30;
    ctx.scale_percent = 200;
    StringCchCopyW(ctx.background_path, MAX_PATH, L"C:\\new.png");
    reset_fault();
    g_wp_fail_call = 2;
    CHECK(config_save_preferences(&ctx) == false, "mid-save write failure reported");
    CHECK(file_equals(ini, before, before_len), "mid-save write failure leaves file unchanged");
    reset_fault();
    free(before);
}

static void test_clamp_on_load(const wchar_t* root) {
    set_case_dir(root, L"clamp");
    wchar_t ini[MAX_PATH]; path_in_case(ini, MAX_PATH, L"JiYuBlind.ini");
    CHECK(write_utf16_file(ini,
        L"[Config]\r\nScale=4\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=3\r\n"
        L"[Update]\r\nCheckIntervalMin=1\r\n"), "write clamp INI");
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));
    config_load(&ctx);
    CHECK(ctx.scale_percent == 100, "scale out of range resets 100");
    CHECK(ctx.diag_interval_min == 5, "diag below 5 clamps 5");
    CHECK(ctx.update_check_interval_min == 60, "update interval clamps 60");
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    wchar_t root[MAX_PATH];
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(root, MAX_PATH, L"%sjyb_test_config_%lu_%lu", tmp,
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount64());
    StringCchCopyW(g_root, MAX_PATH, root);
    if (!make_dir(root)) {
        printf("test_config: cannot create isolated temp dir\n");
        return 2;
    }

    test_fresh_defaults(root);
    test_history_pause(root);
    test_legacy_name_only(root);
    test_both_ini_prefer_new(root);
    test_preserve_unknown_and_credentials(root);
    test_validation(root);
    test_readonly_and_partial_failure(root);
    test_clamp_on_load(root);

    safe_remove_tree(root);
    printf("test_config: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
