// Regression tests for control_panel.c + config.c + notify.c (work items B/C/D).
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>

BOOL WINAPI test_Shell_NotifyIconW(DWORD cmd, PNOTIFYICONDATAW data);
DWORD WINAPI test_GetWindowThreadProcessId(HWND hwnd, LPDWORD pid);
HANDLE WINAPI test_OpenProcess(DWORD access, BOOL inherit, DWORD pid);
BOOL WINAPI test_QueryFullProcessImageNameW(HANDLE proc, DWORD flags, LPWSTR name, PDWORD size);
BOOL WINAPI test_CloseHandle(HANDLE h);
int WINAPI test_MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type);
BOOL CALLBACK test_EnumWindows(WNDENUMPROC proc, LPARAM lparam);
DWORD WINAPI test_GetCurrentProcessId(void);
DWORD WINAPI test_GetModuleFileNameW(HMODULE mod, LPWSTR buf, DWORD size);
BOOL WINAPI test_WritePrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR str, LPCWSTR file);

#define Shell_NotifyIconW test_Shell_NotifyIconW
#define GetWindowThreadProcessId test_GetWindowThreadProcessId
#define OpenProcess test_OpenProcess
#define QueryFullProcessImageNameW test_QueryFullProcessImageNameW
#define CloseHandle test_CloseHandle
#define MessageBoxW test_MessageBoxW
#define EnumWindows test_EnumWindows
#define GetCurrentProcessId test_GetCurrentProcessId
#define GetModuleFileNameW test_GetModuleFileNameW
#define WritePrivateProfileStringW test_WritePrivateProfileStringW
#include "lilith_is_all_you_need.h"
#include "control_panel.c"
#include "config.c"
#include "notify.c"
#include "main_window_proc.c"
#undef Shell_NotifyIconW
#undef GetWindowThreadProcessId
#undef OpenProcess
#undef QueryFullProcessImageNameW
#undef CloseHandle
#undef MessageBoxW
#undef EnumWindows
#undef GetCurrentProcessId
#undef GetModuleFileNameW
#undef WritePrivateProfileStringW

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

// ---- test doubles -------------------------------------------------------
static wchar_t g_exe_dir[MAX_PATH];
static wchar_t g_root[MAX_PATH];
static int g_wp_calls = 0;
static int g_wp_fail_call = 0;
static wchar_t g_msgbox_text[512];
static int g_msgbox_count = 0;
static int g_rebuild_calls = 0;
static bool g_rebuild_ok = true;
static int g_rebuild_fail_at = 0;
static int g_preview_calls = 0;
static wchar_t g_preview_path[MAX_PATH];
static int g_preview_scale = 0;
static int g_autostart_calls = 0;
static bool g_autostart_last = false;
static bool g_autostart_ok = true;
static int g_diag_resched_calls = 0;
static int g_main_cmds[64];
static int g_main_cmd_count = 0;

static struct context* g_test_ctx = NULL;

// list enumeration fake and local UI identity fakes (never persisted)
static HWND g_list_windows[32];
static int g_list_window_count = 0;

struct fake_app_entry {
    HWND hwnd;
    DWORD pid;
    wchar_t exe[128];
};
static struct fake_app_entry g_fake_apps[64];
static int g_fake_app_count = 0;
static struct guard_status_snapshot g_status_snapshot;
static HWND g_status_target_hwnd = NULL;
static struct guard_scope_snapshot g_scope_snapshot;
static int g_display_mode = GUARD_DISPLAY_NORMAL;
static int g_scope_clear_calls = 0;
static bool g_per_target_status = false;
static HWND g_pt_hwnd[16];
static struct guard_status_snapshot g_pt_snap[16];
static int g_pt_count = 0;
static void set_fake_target_status(HWND hwnd, int ok, int pending, int fail, DWORD err) {
    int idx = -1;
    for (int i = 0; i < g_pt_count; i++) if (g_pt_hwnd[i] == hwnd) idx = i;
    if (idx < 0 && g_pt_count < 16) { idx = g_pt_count++; g_pt_hwnd[idx] = hwnd; }
    if (idx < 0) return;
    ZeroMemory(&g_pt_snap[idx], sizeof(g_pt_snap[idx]));
    g_pt_snap[idx].active = 1;
    g_pt_snap[idx].ok = ok;
    g_pt_snap[idx].pending = pending;
    g_pt_snap[idx].fail = fail;
    g_pt_snap[idx].degraded_err = err;
    if (fail && err == 8) StringCchCopyW(g_pt_snap[idx].fail_img, ARRAYSIZE(g_pt_snap[idx].fail_img), L"示例应用B.exe");
}
static wchar_t g_tray_tip[128];
static int g_tray_modify_calls = 0;
static int g_balloon_popup_count = 0;
static wchar_t g_balloon_popup_text[320];
static int g_tel_event_calls = 0;

static void clear_fake_apps(void) {
    ZeroMemory(g_fake_apps, sizeof(g_fake_apps));
    g_fake_app_count = 0;
}

static void set_fake_app(HWND hwnd, DWORD pid, const wchar_t* exe) {
    if (hwnd == NULL || g_fake_app_count >= (int)(sizeof(g_fake_apps) / sizeof(g_fake_apps[0])))
        return;
    struct fake_app_entry* e = &g_fake_apps[g_fake_app_count++];
    e->hwnd = hwnd;
    e->pid = pid;
    StringCchCopyW(e->exe, ARRAYSIZE(e->exe), exe != NULL ? exe : L"");
}

static struct fake_app_entry* find_fake_app_hwnd(HWND hwnd) {
    for (int i = 0; i < g_fake_app_count; i++)
        if (g_fake_apps[i].hwnd == hwnd) return &g_fake_apps[i];
    return NULL;
}

static struct fake_app_entry* find_fake_app_pid(DWORD pid) {
    for (int i = 0; i < g_fake_app_count; i++)
        if (g_fake_apps[i].pid == pid) return &g_fake_apps[i];
    return NULL;
}

DWORD WINAPI test_GetWindowThreadProcessId(HWND hwnd, LPDWORD pid) {
    struct fake_app_entry* e = find_fake_app_hwnd(hwnd);
    if (e != NULL) {
        if (pid != NULL) *pid = e->pid;
        return 1;
    }
    typedef DWORD(WINAPI* Fn)(HWND, LPDWORD);
    static Fn real_fn = NULL;
    if (real_fn == NULL) {
        HMODULE k = GetModuleHandleW(L"user32.dll");
        real_fn = (Fn)(void*)GetProcAddress(k, "GetWindowThreadProcessId");
    }
    return real_fn(hwnd, pid);
}

HANDLE WINAPI test_OpenProcess(DWORD access, BOOL inherit, DWORD pid) {
    if (find_fake_app_pid(pid) != NULL)
        return (HANDLE)(uintptr_t)(0x71000000u | (pid & 0xFFFFu));
    typedef HANDLE(WINAPI* Fn)(DWORD, BOOL, DWORD);
    static Fn real_fn = NULL;
    if (real_fn == NULL) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        real_fn = (Fn)(void*)GetProcAddress(k, "OpenProcess");
    }
    return real_fn(access, inherit, pid);
}

BOOL WINAPI test_QueryFullProcessImageNameW(HANDLE proc, DWORD flags, LPWSTR name, PDWORD size) {
    uintptr_t v = (uintptr_t)proc;
    if ((v & 0xFFFF0000u) == 0x71000000u) {
        struct fake_app_entry* e = find_fake_app_pid((DWORD)(v & 0xFFFFu));
        if (e == NULL || name == NULL || size == NULL || *size == 0) return FALSE;
        wchar_t full[256];
        StringCchPrintfW(full, ARRAYSIZE(full), L"C:\\fake\\%ls", e->exe);
        StringCchCopyW(name, *size, full);
        *size = (DWORD)wcslen(name);
        return TRUE;
    }
    typedef BOOL(WINAPI* Fn)(HANDLE, DWORD, LPWSTR, PDWORD);
    static Fn real_fn = NULL;
    if (real_fn == NULL) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        real_fn = (Fn)(void*)GetProcAddress(k, "QueryFullProcessImageNameW");
    }
    return real_fn(proc, flags, name, size);
}

BOOL WINAPI test_CloseHandle(HANDLE h) {
    uintptr_t v = (uintptr_t)h;
    if ((v & 0xFFFF0000u) == 0x71000000u) return TRUE;
    typedef BOOL(WINAPI* Fn)(HANDLE);
    static Fn real_fn = NULL;
    if (real_fn == NULL) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        real_fn = (Fn)(void*)GetProcAddress(k, "CloseHandle");
    }
    return real_fn(h);
}

BOOL WINAPI test_Shell_NotifyIconW(DWORD cmd, PNOTIFYICONDATAW data) {
    (void)cmd;
    if (data != NULL) {
        if (data->uFlags & NIF_TIP) StringCchCopyW(g_tray_tip, ARRAYSIZE(g_tray_tip), data->szTip);
        if (data->uFlags & NIF_INFO) {
            g_balloon_popup_count++;
            StringCchCopyW(g_balloon_popup_text, ARRAYSIZE(g_balloon_popup_text), data->szInfo);
        }
        g_tray_modify_calls++;
    }
    return TRUE;
}

DWORD WINAPI test_GetCurrentProcessId(void) {
    return 0x7FFFFFFF; // never equal to the test windows' real pid
}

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

int WINAPI test_MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) {
    (void)owner; (void)caption; (void)type;
    g_msgbox_count++;
    if (text != NULL) StringCchCopyW(g_msgbox_text, ARRAYSIZE(g_msgbox_text), text);
    else g_msgbox_text[0] = L'\0';
    return IDOK;
}

BOOL CALLBACK test_EnumWindows(WNDENUMPROC proc, LPARAM lparam) {
    for (int i = 0; i < g_list_window_count; i++) {
        if (!proc(g_list_windows[i], lparam)) return FALSE;
    }
    return TRUE;
}

// ---- production dependencies replaced for tests -------------------------
bool rebuild_background(struct context* ctx) {
    (void)ctx;
    g_rebuild_calls++;
    if (g_rebuild_fail_at > 0 && g_rebuild_calls == g_rebuild_fail_at) return false;
    return g_rebuild_ok;
}

void show_preview_window(const wchar_t* path, int scale) {
    g_preview_calls++;
    if (path) StringCchCopyW(g_preview_path, MAX_PATH, path); else g_preview_path[0] = 0;
    g_preview_scale = scale;
}

bool safety_autostart_apply(struct context* ctx, bool enable) {
    (void)ctx;
    g_autostart_calls++;
    g_autostart_last = enable;
    return g_autostart_ok;
}

void diag_reschedule(struct context* ctx) {
    (void)ctx;
    g_diag_resched_calls++;
}

void diag_init(struct context* ctx) { (void)ctx; }
void diag_shutdown(struct context* ctx) { (void)ctx; }
void diag_trigger_now(struct context* ctx) { (void)ctx; }

/* main_window_proc.c 的托盘/菜单命令依赖；只做计数与安全空实现。 */
UINT safety_show_panel_message(void) {
    static UINT msg = 0;
    if (msg == 0) msg = RegisterWindowMessageW(L"JiYuBlind.ShowPanel");
    return msg;
}
bool safety_confirm_exit(struct context* ctx, HWND owner) { (void)ctx; (void)owner; return true; }
void safety_on_power(struct context* ctx, WPARAM wparam) { (void)ctx; (void)wparam; }
void safety_on_session(struct context* ctx, WPARAM wparam) { (void)ctx; (void)wparam; }
void safety_on_display_change(struct context* ctx) { (void)ctx; }
void safety_update_power(struct context* ctx) { (void)ctx; }
void update_trigger_check(struct context* ctx) { (void)ctx; }
void tel_export_bundle(HWND owner) { (void)owner; }
void tel_open_log_dir(void) {}
void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    (void)level; (void)ev; (void)img; (void)msg; (void)a; (void)b; (void)c;
    g_tel_event_calls++;
}

#define UI_MAX_GUARD_TARGETS 16
static bool g_guard_armed = false;
static HWND g_guard_target = NULL;
static HWND g_guard_last_armed = NULL;
static HWND g_guard_targets[UI_MAX_GUARD_TARGETS];
static int g_guard_target_count = 0;
static int g_guard_arm_calls = 0;
static int g_guard_disarm_calls = 0;
static bool g_reject_arm = false;
static bool g_disarm_fail = false;
static bool g_disarm_unconfirmed = false;

static bool ui_guard_has_target(HWND hwnd) {
    for (int i = 0; i < g_guard_target_count; i++) {
        if (g_guard_targets[i] == hwnd) return true;
    }
    return false;
}
static void ui_guard_remove_target(HWND hwnd) {
    for (int i = 0; i < g_guard_target_count; i++) {
        if (hwnd == NULL || g_guard_targets[i] == hwnd) {
            for (int j = i; j + 1 < g_guard_target_count; j++)
                g_guard_targets[j] = g_guard_targets[j + 1];
            g_guard_target_count--;
            i--;
        }
    }
    if (g_guard_target_count == 0) {
        g_guard_armed = false;
        g_guard_target = NULL;
    }
    else {
        g_guard_target = g_guard_targets[g_guard_target_count - 1];
    }
}

void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (!out) return;
    ZeroMemory(out, sizeof(*out));
    /* 与生产 guard_get_status 一致：未 armed（含已停止/最后目标消失）时快照清零，
       迟到的旧结果不能通过全局状态快照反弹到面板汇总。 */
    if (!g_guard_armed) return;
    if (!g_per_target_status && g_guard_target != NULL && g_status_target_hwnd != NULL &&
        g_status_target_hwnd != g_guard_target) {
        /* 旧目标的迟到结果不属于当前目标：当前目标仍是待确认。 */
        ZeroMemory(out, sizeof(*out));
        out->active = 1;
        out->pending = 1;
        return;
    }
    *out = g_status_snapshot;
}
void guard_get_target_status(struct context* ctx, HWND hwnd, struct guard_status_snapshot* out) {
    (void)ctx;
    if (!out) return;
    ZeroMemory(out, sizeof(*out));
    if (g_per_target_status) {
        for (int i = 0; i < g_pt_count; i++) {
            if (g_pt_hwnd[i] == hwnd) { *out = g_pt_snap[i]; return; }
        }
        return;
    }
    if (!g_guard_armed || hwnd == NULL || !ui_guard_has_target(hwnd)) return;
    out->active = 1;
    if (g_status_target_hwnd != NULL && g_status_target_hwnd != hwnd) {
        if (hwnd == g_guard_target) {
            out->pending = 1;
        }
        else if (g_status_snapshot.ok > 0 && g_status_snapshot.fail == 0) {
            out->ok = 1;
        }
        else if (g_status_snapshot.fail > 0) {
            out->fail = 1;
        }
        else {
            out->pending = 1;
        }
        return;
    }
    out->ok = g_status_snapshot.ok > 0 ? 1 : 0;
    out->fail = g_status_snapshot.fail > 0 ? 1 : 0;
    out->pending = g_status_snapshot.pending > 0 ? 1 :
        (!out->ok && !out->fail) ? 1 : 0;
    out->degraded_err = g_status_snapshot.degraded_err;
    StringCchCopyW(out->fail_img, ARRAYSIZE(out->fail_img), g_status_snapshot.fail_img);
}
bool guard_arm_window(struct context* ctx, HWND hwnd) {
    g_guard_arm_calls++;
    if (g_reject_arm || hwnd == NULL) return false;
    if (!ui_guard_has_target(hwnd)) {
        if (g_guard_target_count < UI_MAX_GUARD_TARGETS)
            g_guard_targets[g_guard_target_count++] = hwnd;
    }
    g_guard_armed = true;
    g_guard_target = hwnd;
    g_guard_last_armed = hwnd;
    if (ctx) ctx->guard.armed = true;
    /* 新操作开始后旧结果不能继续挂在当前目标上。 */
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_snapshot.active = 1;
    g_status_target_hwnd = hwnd;
    if (g_scope_snapshot.kind != GUARD_SCOPE_NONE &&
        (g_scope_snapshot.candidate_hwnd == hwnd || g_scope_snapshot.source_hwnd == hwnd)) {
        ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    }
    return true;
}
bool guard_disarm_window(struct context* ctx, HWND hwnd) {
    g_guard_disarm_calls++;
    if (g_disarm_fail) return false;
    if (g_disarm_unconfirmed) {
        if (ctx) ctx->guard.armed = true;
        return true;
    }
    ui_guard_remove_target(hwnd);
    if (ctx) ctx->guard.armed = g_guard_armed;
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_target_hwnd = NULL;
    return true;
}
bool guard_disarm_all(struct context* ctx) {
    g_guard_disarm_calls++;
    if (g_disarm_fail) return false;
    if (g_disarm_unconfirmed) {
        if (ctx) ctx->guard.armed = true;
        return true;
    }
    g_guard_target_count = 0;
    g_guard_armed = false;
    g_guard_target = NULL;
    if (ctx) ctx->guard.armed = false;
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_target_hwnd = NULL;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    g_scope_clear_calls++;
    return true;
}
bool guard_is_armed(struct context* ctx) {
    (void)ctx;
    return g_guard_armed && g_guard_target_count > 0;
}
int guard_target_count(struct context* ctx) {
    (void)ctx;
    return g_guard_armed ? g_guard_target_count : 0;
}
bool guard_is_target_armed(struct context* ctx, HWND hwnd) {
    (void)ctx;
    return g_guard_armed && hwnd != NULL && ui_guard_has_target(hwnd);
}
HWND guard_target_hwnd(struct context* ctx) { (void)ctx; return g_guard_target; }
int guard_count(struct context* ctx) {
    (void)ctx;
    return g_guard_target_count;
}
HWND guard_hwnd_at(struct context* ctx, int index) {
    (void)ctx;
    if (index < 0 || index >= g_guard_target_count) return NULL;
    return g_guard_targets[index];
}
void guard_tick(struct context* ctx) { (void)ctx; }
void guard_kick(struct context* ctx) { (void)ctx; }
void guard_get_scope_status(struct context* ctx, struct guard_scope_snapshot* out) {
    (void)ctx;
    if (out) *out = g_scope_snapshot;
}
void guard_scope_clear(struct context* ctx) {
    (void)ctx;
    g_scope_clear_calls++;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
}
int guard_window_display_mode(HWND hwnd) {
    (void)hwnd;
    return g_display_mode;
}
void guard_scope_format_text(int kind, int ok_count, wchar_t* out, size_t cap) {
    if (out == NULL || cap == 0) return;
    if (kind == GUARD_SCOPE_UNJOINED_FULLSCREEN)
        StringCchCopyW(out, cap, L"全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。");
    else if (kind == GUARD_SCOPE_ORIGINAL_CLOSED && ok_count > 0)
        StringCchPrintfW(out, cap, L"原窗口已关闭。请核对全屏窗口。其余已应用 %d 个窗口仍受保护。", ok_count);
    else if (kind == GUARD_SCOPE_ORIGINAL_CLOSED)
        StringCchCopyW(out, cap, L"原窗口已关闭。请核对全屏窗口。");
    else if (kind == GUARD_SCOPE_UNCERTAIN)
        StringCchCopyW(out, cap, L"全屏待确认。请核对当前窗口。");
    else out[0] = L'\0';
}

// ---- helpers ------------------------------------------------------------
static LRESULT CALLBACK test_main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND) {
        if (g_main_cmd_count < (int)(sizeof(g_main_cmds) / sizeof(g_main_cmds[0]))) {
            g_main_cmds[g_main_cmd_count++] = LOWORD(wp);
        }
        return 0;
    }
    if (msg == WM_JYB_STATUS || msg == WM_JYB_NOTIFY) {
        if (g_test_ctx != NULL) notify_handle_message(g_test_ctx, msg, wp, lp);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND create_main_window(void) {
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = test_main_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"JybTestMainWindow";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"test-main", WS_POPUP,
                           0, 0, 1, 1, NULL, NULL, wc.hInstance, NULL);
}

static HWND create_lilith_window(struct context* ctx) {
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = lilith_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"JybTestLilithMain";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"JiYuBlind", WS_POPUP,
                           0, 0, 1, 1, NULL, NULL, wc.hInstance, ctx);
}

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool is_under_own_root(const wchar_t* path) {
    size_t n = wcslen(g_root);
    if (n == 0 || path == NULL) return false;
    return _wcsnicmp(path, g_root, n) == 0 && (path[n] == L'\\' || path[n] == L'\0');
}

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

static void safe_delete_file(const wchar_t* path) {
    if (is_under_own_root(path)) DeleteFileW(path);
}

static void path_in_case(wchar_t* out, size_t cap, const wchar_t* name) {
    StringCchPrintfW(out, cap, L"%s\\%s", g_exe_dir, name);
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
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) { free(buf); CloseHandle(h); return false; }
    buf[got] = 0; CloseHandle(h);
    *out = buf; *out_len = got;
    return true;
}

static bool file_equals_raw(const wchar_t* path, const unsigned char* data, DWORD len) {
    unsigned char* cur = NULL; DWORD cur_len = 0;
    if (!read_all(path, &cur, &cur_len)) return false;
    bool eq = cur_len == len && memcmp(cur, data, len) == 0;
    free(cur);
    return eq;
}

static void reset_counters(void) {
    g_wp_calls = 0; g_wp_fail_call = 0;
    g_msgbox_count = 0; g_msgbox_text[0] = 0;
    g_rebuild_calls = 0; g_rebuild_ok = true; g_rebuild_fail_at = 0;
    g_preview_calls = 0; g_preview_path[0] = 0; g_preview_scale = 0;
    g_autostart_calls = 0; g_diag_resched_calls = 0;
    g_autostart_ok = true;
    g_main_cmd_count = 0;
    g_guard_armed = false; g_guard_target = NULL; g_guard_last_armed = NULL;
    g_guard_target_count = 0;
    g_guard_arm_calls = 0; g_guard_disarm_calls = 0; g_reject_arm = false;
    g_disarm_fail = false; g_disarm_unconfirmed = false;
    g_tel_event_calls = 0;
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_target_hwnd = NULL;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    g_display_mode = GUARD_DISPLAY_NORMAL;
    g_per_target_status = false;
    g_pt_count = 0;
    ZeroMemory(g_pt_hwnd, sizeof(g_pt_hwnd));
    ZeroMemory(g_pt_snap, sizeof(g_pt_snap));
    g_scope_clear_calls = 0;
    g_tray_tip[0] = 0; g_tray_modify_calls = 0;
    g_balloon_popup_count = 0; g_balloon_popup_text[0] = 0;
    clear_fake_apps();
}

static void get_item_text(HWND dlg, int id, wchar_t* buf, int cap) {
    buf[0] = 0;
    GetDlgItemTextW(dlg, id, buf, cap);
}

struct fixture {
    struct context ctx;
    HWND main_wnd;
    HWND panel;
    wchar_t dir[MAX_PATH];
    wchar_t ini[MAX_PATH];
};

static void fixture_init(struct fixture* f, const wchar_t* root, const wchar_t* name,
                         const wchar_t* ini_text, bool readonly) {
    ZeroMemory(f, sizeof(*f));
    StringCchPrintfW(g_exe_dir, MAX_PATH, L"%s\\%s", root, name);
    StringCchCopyW(f->dir, MAX_PATH, g_exe_dir);
    make_dir(g_exe_dir);
    path_in_case(f->ini, MAX_PATH, L"JiYuBlind.ini");
    wchar_t legacy[MAX_PATH]; path_in_case(legacy, MAX_PATH, L"NoMoreCapture.ini");
    SetFileAttributesW(f->ini, FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesW(legacy, FILE_ATTRIBUTE_NORMAL);
    safe_delete_file(f->ini); safe_delete_file(legacy);
    wchar_t tmp[MAX_PATH]; path_in_case(tmp, MAX_PATH, L"JiYuBlind.ini.tmp"); safe_delete_file(tmp);
    if (ini_text != NULL) {
        BOOL wok = write_utf16_file(f->ini, ini_text);
        if (!wok) {
            char p8[MAX_PATH * 2] = { 0 };
            WideCharToMultiByte(CP_UTF8, 0, f->ini, -1, p8, sizeof(p8), NULL, NULL);
            printf("DEBUG fixture write failed path=[%s] err=%lu\n", p8, (unsigned long)GetLastError());
        }
        CHECK(wok, "fixture INI written");
        if (readonly) SetFileAttributesW(f->ini, FILE_ATTRIBUTE_READONLY);
    }
    f->ctx.instance = GetModuleHandleW(NULL);
    config_load(&f->ctx);
    f->main_wnd = create_main_window();
    f->ctx.window_hwnd = f->main_wnd;
    g_test_ctx = &f->ctx;
    notify_init(&f->ctx);
    f->panel = CreateDialogParamW(f->ctx.instance, MAKEINTRESOURCEW(IDD_CONTROL_PANEL),
                                  f->main_wnd, dlg_proc, (LPARAM)&f->ctx);
    f->ctx.panel_ctx.panel_hwnd = f->panel;
    CHECK(f->panel != NULL, "control panel dialog created");
}

static void fixture_show(struct fixture* f) {
    SendMessageW(f->panel, WM_SHOWWINDOW, TRUE, 0);
}

static void fixture_destroy(struct fixture* f) {
    if (f->panel) DestroyWindow(f->panel);
    if (f->main_wnd) DestroyWindow(f->main_wnd);
    notify_shutdown();
    g_test_ctx = NULL;
}

// ---- window fixtures for list enumeration -------------------------------
static void create_list_windows(void) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    g_list_window_count = 0;
    clear_fake_apps();
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"Alpha Window",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"Duplicate",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"Duplicate",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    wchar_t long_title[700];
    for (int i = 0; i < 650; i++) long_title[i] = L'A' + (i % 26);
    long_title[650] = 0;
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", long_title,
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Tool Window",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"Hidden Window",
        WS_POPUP, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    for (int i = 0; i < 4; i++) set_fake_app(g_list_windows[i], 4101, L"示例应用.exe");
}

static void destroy_list_windows(void) {
    for (int i = 0; i < g_list_window_count; i++) {
        if (g_list_windows[i]) DestroyWindow(g_list_windows[i]);
    }
    g_list_window_count = 0;
    clear_fake_apps();
}

// ---- tests --------------------------------------------------------------
static void test_empty_and_list_behavior(const wchar_t* root) {
    reset_counters();
    g_list_window_count = 0; // empty
    struct fixture f;
    fixture_init(&f, root, L"list", NULL, false);
    fixture_show(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t text[512], btn[128], sum[256], status[1024];
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0, "empty list count 0");
    CHECK(wcscmp(text, L"暂无可选窗口") == 0, "empty list first line");
    CHECK(wcscmp(sum, L"打开窗口后，请刷新列表") == 0, "empty list second line next step");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "empty list no selection");
    CHECK(IsWindowEnabled(apply) == FALSE, "apply disabled when empty");
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    CHECK(wcscmp(btn, L"应用") == 0, "apply button text when empty");
    CHECK(g_msgbox_count == 0, "empty list no modal warning");

    // Populate the fake desktop and refresh.
    create_list_windows();
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    int count = (int)SendMessageW(list, LB_GETCOUNT, 0, 0);
    CHECK(count == 4, "visible non-tool non-empty windows listed (including duplicate and long)");
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(text, L"尚未选择窗口") == 0, "unselected first line");
    CHECK(wcscmp(sum, L"选择窗口后点击应用") == 0, "unselected second line next step");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "no default selection after refresh");
    CHECK(IsWindowEnabled(apply) == FALSE, "apply disabled without selection");
    CHECK(SendMessageW(list, LB_GETHORIZONTALEXTENT, 0, 0) > 0, "long title sets horizontal extent");
    // Item data stores the HWND, while duplicate titles stay separate rows.
    CHECK((HWND)SendMessageW(list, LB_GETITEMDATA, 0, 0) == g_list_windows[0],
          "list item data stores window handle");
    wchar_t item0[512], item1[512];
    SendMessageW(list, LB_GETTEXT, 1, (LPARAM)item0);
    SendMessageW(list, LB_GETTEXT, 2, (LPARAM)item1);
    CHECK(wcsstr(item0, L"Duplicate") != NULL && wcsstr(item1, L"Duplicate") != NULL,
          "duplicate titles both listed as separate rows");
    CHECK(item0[0] == L'[' && item1[0] == L'[' && wcscmp(item0, item1) != 0,
          "duplicate rows receive visible local distinction prefixes");

    // Selecting a row enables apply and shows the single-window hint.
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    CHECK(wcscmp(text, L"此窗口尚未应用") == 0, "selected unjoined first line");
    CHECK(wcscmp(sum, L"点击“应用”保护此窗口") == 0, "selected unjoined second line");
    CHECK(IsWindowEnabled(apply) == TRUE, "apply enabled after selection");
    CHECK(wcscmp(btn, L"应用") == 0, "apply button text when selected");
    CHECK(g_guard_arm_calls == 0 && g_autostart_calls == 0 && g_diag_resched_calls == 0 && g_rebuild_calls == 0,
          "selection triggers no background action");

    // Refresh clears selection and disables apply.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "refresh clears selection");
    CHECK(wcscmp(text, L"尚未选择窗口") == 0 &&
          wcscmp(sum, L"选择窗口后点击应用") == 0, "refresh resets two-line hint");
    CHECK(IsWindowEnabled(apply) == FALSE, "refresh disables apply");

    // Enter / double-click must not apply; the Apply button must.
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_DBLCLK), (LPARAM)list);
    CHECK(g_guard_arm_calls == 0, "enter/double-click do not apply");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == 0, "enter/double-click keep selection");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == g_list_windows[0],
          "apply forwards selected window handle");
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(btn, L"取消保护") == 0 && wcscmp(text, L"正在应用，请稍候") == 0 &&
          wcscmp(sum, L"请稍候") == 0 && wcsstr(text, L"成功") == NULL,
          "pending selected row shows cancel action without claiming protection");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    notify_refresh_status(&f.ctx);
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(btn, L"取消保护") == 0 && wcscmp(text, L"此窗口已应用") == 0 &&
          wcsstr(sum, L"已应用 1 个") != NULL,
          "confirmed selected row shows applied state and roster summary");
    // Clicking again cancels protection.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false, "second click cancels protection");
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(btn, L"应用") == 0 && wcscmp(text, L"已停止") == 0 &&
          wcsstr(sum, L"点击“应用”") != NULL, "cancel restores apply state");

    // Add another row to the protection roster without dropping row 0.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 2 && g_guard_target == g_list_windows[0], "protect row 0 again");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = g_list_windows[0];
    SendMessageW(list, LB_SETCURSEL, 1, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(btn, L"应用") == 0 && wcscmp(text, L"此窗口尚未应用") == 0 &&
          wcsstr(sum, L"已应用 1 个") != NULL,
          "different row shows apply while another window protected");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 3 && g_guard_target == g_list_windows[1] &&
          guard_target_count(&f.ctx) == 2 &&
          guard_is_target_armed(&f.ctx, g_list_windows[0]) &&
          guard_is_target_armed(&f.ctx, g_list_windows[1]),
          "apply adds protected target instead of replacing the previous window");
    // Simulate target closure/status refresh: panel update resets button, keeps selection.
    g_guard_armed = false; g_guard_target = NULL; g_guard_target_count = 0;
    f.ctx.guard.armed = false;
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_target_hwnd = NULL;
    notify_refresh_status(&f.ctx);
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcscmp(btn, L"应用") == 0 && wcscmp(text, L"已停止") == 0 &&
          wcsstr(sum, L"点击“应用”保护此窗口") != NULL,
          "panel update after target loss resets apply state");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == 1, "panel update keeps selection");

    // Failure to protect shows inline hint and leaves guard unarmed.
    g_reject_arm = true;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    CHECK(wcscmp(text, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"无法保护所选窗口") != NULL && g_guard_armed == false,
          "rejected target shows line1 retry and detail failure reason");
    g_reject_arm = false;

    // Close panel hides, re-show refreshes and clears selection.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
    CHECK(IsWindowVisible(f.panel) == FALSE, "cancel hides panel");
    CHECK(IsWindow(f.panel) != FALSE, "cancel does not destroy panel");
    SendMessageW(f.panel, WM_SHOWWINDOW, TRUE, 0);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 128);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "reopen clears selection");
    CHECK(wcscmp(text, L"尚未选择窗口") == 0 &&
          wcscmp(sum, L"选择窗口后点击应用") == 0, "reopen resets two-line hint");
    CHECK(IsWindowEnabled(apply) == FALSE && wcscmp(btn, L"应用") == 0, "reopen disables apply");

    // Target window closed before refresh: it disappears, no auto-selection.
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    DestroyWindow(g_list_windows[0]);
    g_list_windows[0] = NULL;
    int newn = 0;
    for (int i = 0; i < g_list_window_count; i++) {
        if (g_list_windows[i] != NULL && IsWindow(g_list_windows[i])) g_list_windows[newn++] = g_list_windows[i];
    }
    g_list_window_count = newn;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 3, "closed window disappears on refresh");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "closed window does not auto-select another");
    CHECK(IsWindowEnabled(apply) == FALSE, "apply disabled after target closes on refresh");

    // Status/notification refresh only updates the read-only status box.
    SendMessageW(list, LB_SETCURSEL, 1, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    /* 清除上一步同步拒绝留下的失败尝试，避免与“仅刷新公告/更新”语义混淆。 */
    notify_operation_begin(&f.ctx, g_list_windows[1]);
    notify_set_update_text(L"发现新版本 v9.9.9");
    notify_refresh_status(&f.ctx);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(wcsstr(status, L"更新：发现新版本 v9.9.9") != NULL, "detail area shows update text");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == 1, "status refresh keeps selection");
    CHECK(wcscmp(text, L"此窗口尚未应用") == 0 &&
          wcscmp(sum, L"点击“应用”保护此窗口") == 0, "status refresh keeps two-line hint");
    CHECK(IsWindowEnabled(apply) == TRUE, "status refresh keeps apply enabled for selection");

    // Panel close button (X) hides rather than exits.
    SendMessageW(f.panel, WM_CLOSE, 0, 0);
    CHECK(IsWindow(f.panel) != FALSE && IsWindowVisible(f.panel) == FALSE, "WM_CLOSE hides panel");

    fixture_destroy(&f);
    destroy_list_windows();
}

static void test_pause_notice_write_failure(const wchar_t* root) {
    reset_counters();
    const wchar_t* history =
        L"[Config]\r\nWhiteList=1\r\nMode=1\r\n"
        L"[Guard]\r\nLastArmed=1\r\nAutoRestore=1\r\n";
    struct fixture f;
    fixture_init(&f, root, L"pause_ok", history, false);
    fixture_show(&f);
    wchar_t text[256];
    get_item_text(f.panel, IDC_MIGRATION, text, 256);
    CHECK(wcscmp(text, L"旧规则已暂停，其他设置已保留。") == 0, "migration notice shown");
    wchar_t ini_val[16] = { 0 };
    GetPrivateProfileStringW(L"Guard", L"PauseNoticeSeen", L"", ini_val, 16, f.ini);
    CHECK(wcscmp(ini_val, L"1") == 0, "PauseNoticeSeen written when writable");
    CHECK(f.ctx.show_pause_notice == false, "notice cleared in memory");
    CHECK(f.ctx.last_armed == 0 && f.ctx.auto_restore == 0 && f.ctx.decoy.mode == 0,
          "rules remain paused after notice");
    fixture_destroy(&f);

    // Read-only INI: notice write fails, next load still shows notice, rules stay paused.
    reset_counters();
    struct fixture ro;
    fixture_init(&ro, root, L"pause_ro", history, true);
    fixture_show(&ro);
    get_item_text(ro.panel, IDC_MIGRATION, text, 256);
    CHECK(wcscmp(text, L"旧规则已暂停，其他设置已保留。") == 0, "read-only notice still shown");
    CHECK(ro.ctx.last_armed == 0 && ro.ctx.auto_restore == 0 && ro.ctx.decoy.mode == 0,
          "read-only notice keeps rules paused");
    fixture_destroy(&ro);

    struct context reload; ZeroMemory(&reload, sizeof(reload));
    config_load(&reload);
    CHECK(reload.show_pause_notice == true, "read-only notice repeats next start");
    CHECK(reload.last_armed == 0 && reload.auto_restore == 0 && reload.decoy.mode == 0,
          "read-only rules stay paused next start");
}

static HWND open_prefs(struct fixture* f) {
    return CreateDialogParamW(f->ctx.instance, MAKEINTRESOURCEW(IDD_PREFERENCES),
                              NULL, preferences, (LPARAM)&f->ctx);
}

static void send_ok(HWND dlg) {
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
}

static void send_cancel(HWND dlg) {
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
}

static void cleanup_pref_dialog(HWND dlg) {
    if (dlg != NULL && IsWindow(dlg)) DestroyWindow(dlg);
}

static void test_preferences_validation_and_save(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini =
        L"[Config]\r\nAutoStart=1\r\nScale=100\r\nBackground=C:\\old.png\r\nWhiteList=1\r\nMode=1\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=120\r\nUrl=https://example.invalid/ingest\r\nKey=diag-secret\r\n"
        L"[Update]\r\nUrl=https://example.invalid\r\nKey=update-secret\r\nEnabled=1\r\n"
        L"[Extra]\r\nKeep=me\r\n";
    struct fixture f;
    fixture_init(&f, root, L"prefs", base_ini, false);
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(read_all(f.ini, &before, &before_len), "snapshot prefs INI");
    int base_autostart = f.ctx.autostart;
    int base_diag = f.ctx.diag_interval_min;
    int base_scale = f.ctx.scale_percent;
    wchar_t base_bg[MAX_PATH];
    StringCchCopyW(base_bg, MAX_PATH, f.ctx.background_path);

    struct { const wchar_t* diag; const wchar_t* scale; const wchar_t* bg; bool expect_ok; const char* label; } cases[] = {
        { L"4",    L"100", L"C:\\old.png", false, "diag 4 rejected" },
        { L"1441", L"100", L"C:\\old.png", false, "diag 1441 rejected" },
        { L"",     L"100", L"C:\\old.png", false, "empty diag rejected" },
        { L"999999999999", L"100", L"C:\\old.png", false, "huge diag rejected" },
        { L"120",  L"4",   L"C:\\old.png", false, "scale 4 rejected" },
        { L"120",  L"1001",L"C:\\old.png", false, "scale 1001 rejected" },
        { L"120",  L"",    L"C:\\old.png", false, "empty scale rejected" },
        { L"120",  L"999999999999", L"C:\\old.png", false, "huge scale rejected" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset_counters();
        HWND dlg = open_prefs(&f);
        CHECK(dlg != NULL, "preferences dialog created");
        SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, cases[i].diag);
        SetDlgItemTextW(dlg, IDC_BG_SCALE, cases[i].scale);
        SetDlgItemTextW(dlg, IDC_BG_PATH, cases[i].bg);
        send_ok(dlg);
        CHECK(g_msgbox_count == 1, cases[i].label);
        CHECK(f.ctx.autostart == base_autostart && f.ctx.diag_interval_min == base_diag &&
              f.ctx.scale_percent == base_scale && wcscmp(f.ctx.background_path, base_bg) == 0,
              "invalid input does not change context");
        CHECK(file_equals_raw(f.ini, before, before_len), "invalid input does not change INI");
        cleanup_pref_dialog(dlg);
    }

    // Boundary values accepted: diag 0 closes, diag 5 / 1440 allowed, scale 5 / 1000 allowed.
    struct { const wchar_t* diag; const wchar_t* scale; } good[] = {
        { L"0", L"5" }, { L"1440", L"1000" }, { L"5", L"100" }
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        reset_counters();
        struct fixture g;
        fixture_init(&g, root, L"prefs_good", base_ini, false);
        HWND dlg = open_prefs(&g);
        CHECK(dlg != NULL, "preferences dialog created for good case");
        SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, good[i].diag);
        SetDlgItemTextW(dlg, IDC_BG_SCALE, good[i].scale);
        SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\old.png");
        send_ok(dlg);
        CHECK(g_msgbox_count == 0, "valid preference save shows no warning");
        CHECK(config_load != NULL, "config_load symbol");
        wchar_t got_diag[32] = { 0 }, got_scale[32] = { 0 };
        GetPrivateProfileStringW(L"Telemetry", L"DiagIntervalMin", L"", got_diag, 32, g.ini);
        GetPrivateProfileStringW(L"Config", L"Scale", L"", got_scale, 32, g.ini);
        CHECK(wcscmp(got_diag, good[i].diag) == 0, "saved diag interval matches");
        CHECK(wcscmp(got_scale, good[i].scale) == 0, "saved scale matches");
        CHECK(g_rebuild_calls == (wcscmp(good[i].scale, L"100") == 0 ? 0 : 1),
              "rebuild only when scale/background changes");
        CHECK(g_autostart_calls == 1 && g_diag_resched_calls == 1,
              "autostart/diag called once");
        cleanup_pref_dialog(dlg);
        fixture_destroy(&g);
    }

    // Preview uses dialog values but must not mutate the active background/scale.
    reset_counters();
    HWND dlg = open_prefs(&f);
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"200");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\preview.png");
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_BG_PREVIEW, BN_CLICKED), 0);
    CHECK(g_preview_calls == 1, "preview invoked");
    CHECK(wcscmp(g_preview_path, L"C:\\preview.png") == 0 && g_preview_scale == 200, "preview uses dialog values");
    CHECK(f.ctx.scale_percent == base_scale && wcscmp(f.ctx.background_path, base_bg) == 0,
          "preview does not change active background");
    CHECK(g_msgbox_count == 0, "preview shows no modal warning for valid scale");
    // Cancel leaves stored config unchanged.
    SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, L"60");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"300");
    send_cancel(dlg);
    CHECK(f.ctx.scale_percent == base_scale && wcscmp(f.ctx.background_path, base_bg) == 0,
          "cancel does not change context");
    CHECK(file_equals_raw(f.ini, before, before_len), "cancel leaves INI unchanged");
    cleanup_pref_dialog(dlg);

    // Save changes only the four editable keys and preserves everything else.
    reset_counters();
    dlg = open_prefs(&f);
    CheckDlgButton(dlg, IDC_AUTOSTART, BST_UNCHECKED);
    SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, L"0");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"250");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\new\\bg.png");
    send_ok(dlg);
    CHECK(g_msgbox_count == 0, "save success no warning");
    CHECK(wcscmp(f.ctx.background_path, L"C:\\new\\bg.png") == 0 && f.ctx.scale_percent == 250 &&
          f.ctx.diag_interval_min == 0 && f.ctx.autostart == 0, "context updated on save");
    CHECK(g_rebuild_calls == 1, "background rebuild attempted on save");
    CHECK(g_autostart_calls == 1 && g_autostart_last == false, "autostart applied");
    CHECK(g_diag_resched_calls == 1, "diag rescheduled");
    wchar_t val[128] = { 0 };
    GetPrivateProfileStringW(L"Config", L"AutoStart", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"0") == 0, "AutoStart saved 0");
    GetPrivateProfileStringW(L"Telemetry", L"DiagIntervalMin", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"0") == 0, "DiagIntervalMin saved 0");
    GetPrivateProfileStringW(L"Config", L"Scale", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"250") == 0, "Scale saved 250");
    GetPrivateProfileStringW(L"Config", L"Background", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"C:\\new\\bg.png") == 0, "Background saved");
    CHECK(GetPrivateProfileIntW(L"Config", L"WhiteList", -1, f.ini) == 1, "WhiteList preserved");
    CHECK(GetPrivateProfileIntW(L"Config", L"Mode", -1, f.ini) == 1, "Mode preserved");
    GetPrivateProfileStringW(L"Telemetry", L"Key", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"diag-secret") == 0, "diag key preserved");
    GetPrivateProfileStringW(L"Update", L"Key", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"update-secret") == 0, "update key preserved");
    GetPrivateProfileStringW(L"Extra", L"Keep", L"", val, 128, f.ini);
    CHECK(wcscmp(val, L"me") == 0, "unknown key preserved");
    cleanup_pref_dialog(dlg);

    // Rebuild failure keeps the dialog open and reports a background error.
    reset_counters();
    g_rebuild_ok = false;
    SetFileAttributesW(f.ini, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(f.ini);
    CHECK(write_utf16_file(f.ini, base_ini), "reset prefs INI for rebuild-failure test");
    StringCchCopyW(g_exe_dir, MAX_PATH, f.dir);
    ZeroMemory(&f.ctx, sizeof(f.ctx));
    f.ctx.instance = GetModuleHandleW(NULL);
    f.ctx.window_hwnd = f.main_wnd;
    config_load(&f.ctx);
    dlg = open_prefs(&f);
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"150");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\missing.png");
    send_ok(dlg);
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"无法加载背景") != NULL,
          "rebuild failure reports background error");
    CHECK(g_autostart_calls == 0 && g_diag_resched_calls == 0, "rebuild failure stops before side effects");
    wchar_t val2[128] = { 0 };
    GetPrivateProfileStringW(L"Config", L"Scale", L"", val2, 128, f.ini);
    CHECK(wcscmp(val2, L"100") == 0, "rebuild failure leaves saved config unchanged");
    cleanup_pref_dialog(dlg);

    // Read-only INI: save failure reports write failure and leaves file unchanged.
    reset_counters();
    SetFileAttributesW(f.ini, FILE_ATTRIBUTE_READONLY);
    unsigned char* ro_before = NULL; DWORD ro_len = 0;
    CHECK(read_all(f.ini, &ro_before, &ro_len), "snapshot read-only prefs INI");
    config_load(&f.ctx);
    dlg = open_prefs(&f);
    CheckDlgButton(dlg, IDC_AUTOSTART, BST_UNCHECKED);
    SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, L"30");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"125");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\old.png");
    send_ok(dlg);
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"未能全部写入配置文件") != NULL,
          "read-only save shows write failure");
    CHECK(f.ctx.autostart == 1 && f.ctx.diag_interval_min == 120 &&
          f.ctx.scale_percent == 100 && wcscmp(f.ctx.background_path, L"C:\\old.png") == 0,
          "failed save restores committed preference values");
    CHECK(file_equals_raw(f.ini, ro_before, ro_len), "read-only save leaves file unchanged");
    CHECK(IsWindow(dlg) != FALSE, "read-only save keeps preferences dialog open");
    CHECK(g_autostart_calls == 0 && g_diag_resched_calls == 0, "failed save has no startup or scheduling effects");
    CHECK(g_rebuild_calls == 2, "failed save rebuilds previous background");
    SetFileAttributesW(f.ini, FILE_ATTRIBUTE_NORMAL);
    reset_counters();
    g_autostart_ok = false;
    send_ok(dlg);
    CHECK(g_autostart_calls == 1 && !g_autostart_last && g_diag_resched_calls == 1,
          "retry applies saved preferences once");
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"开机自启动") != NULL,
          "registry failure after save is visible");
    CHECK(f.ctx.committed_diag_interval_min == 30 && f.ctx.committed_autostart == 0,
          "retry commits requested values");
    cleanup_pref_dialog(dlg);
    free(ro_before);
    free(before);
    fixture_destroy(&f);
}

static void test_preferences_failure_edges(const wchar_t* root) {
    const wchar_t* base_ini =
        L"[Config]\r\nAutoStart=1\r\nScale=100\r\nBackground=C:\\old.png\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=120\r\nUrl=https://example.invalid/ingest\r\nKey=diag-secret\r\n"
        L"[Update]\r\nUrl=https://example.invalid\r\nKey=update-secret\r\nEnabled=1\r\n"
        L"[Extra]\r\nKeep=me\r\n";

    // A) Write failure without background/scale change: no rebuild, no side effects.
    reset_counters();
    struct fixture a;
    fixture_init(&a, root, L"prefs_fail_nobg", base_ini, false);
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(read_all(a.ini, &before, &before_len), "snapshot no-bg-change INI");
    SetFileAttributesW(a.ini, FILE_ATTRIBUTE_READONLY);
    HWND dlg = open_prefs(&a);
    CHECK(dlg != NULL, "no-bg-change prefs dialog created");
    CheckDlgButton(dlg, IDC_AUTOSTART, BST_UNCHECKED);
    SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, L"45");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"100");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\old.png");
    send_ok(dlg);
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"未能全部写入配置文件") != NULL,
          "no-bg-change write failure shows message");
    CHECK(IsWindow(dlg) != FALSE, "no-bg-change write failure keeps dialog open");
    CHECK(g_rebuild_calls == 0, "no background change triggers no rebuild on save failure");
    CHECK(g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "no-bg-change write failure has zero autostart/diag side effects");
    CHECK(a.ctx.autostart == 1 && a.ctx.diag_interval_min == 120 &&
          a.ctx.scale_percent == 100 && wcscmp(a.ctx.background_path, L"C:\\old.png") == 0,
          "no-bg-change failure restores committed values");
    CHECK(file_equals_raw(a.ini, before, before_len), "no-bg-change failure leaves INI unchanged");
    // Retry once writable: successful save applies side effects exactly once.
    SetFileAttributesW(a.ini, FILE_ATTRIBUTE_NORMAL);
    reset_counters();
    send_ok(dlg);
    CHECK(g_msgbox_count == 0, "no-bg-change retry save succeeds without warning");
    CHECK(g_autostart_calls == 1 && g_autostart_last == false && g_diag_resched_calls == 1,
          "no-bg-change retry applies side effects once");
    CHECK(g_rebuild_calls == 0, "no-bg-change retry does not rebuild background");
    CHECK(a.ctx.committed_autostart == 0 && a.ctx.committed_diag_interval_min == 45,
          "no-bg-change retry commits requested values");
    cleanup_pref_dialog(dlg);
    free(before);
    fixture_destroy(&a);

    // B) Background changed, then write failure, and the committed old image
    //    cannot be restored: warning must say so; no side effects occur.
    reset_counters();
    struct fixture b;
    fixture_init(&b, root, L"prefs_fail_oldbg", base_ini, false);
    before = NULL; before_len = 0;
    CHECK(read_all(b.ini, &before, &before_len), "snapshot old-image-unrestorable INI");
    SetFileAttributesW(b.ini, FILE_ATTRIBUTE_READONLY);
    dlg = open_prefs(&b);
    CHECK(dlg != NULL, "old-image prefs dialog created");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"150");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\new.png");
    g_rebuild_fail_at = 2; // first rebuild (new background) succeeds; restore fails
    send_ok(dlg);
    CHECK(g_rebuild_calls == 2, "old-image restore attempted after write failure");
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"原背景也未能恢复") != NULL,
          "unrestorable old background warning is explicit");
    CHECK(g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "unrestorable old image still has zero side effects");
    CHECK(IsWindow(dlg) != FALSE, "unrestorable old image keeps dialog open");
    CHECK(b.ctx.autostart == 1 && b.ctx.diag_interval_min == 120 &&
          b.ctx.scale_percent == 100 && wcscmp(b.ctx.background_path, L"C:\\old.png") == 0,
          "unrestorable old image restores committed fields");
    CHECK(file_equals_raw(b.ini, before, before_len), "unrestorable old image leaves INI unchanged");
    SetFileAttributesW(b.ini, FILE_ATTRIBUTE_NORMAL);
    cleanup_pref_dialog(dlg);
    free(before);
    fixture_destroy(&b);

    // C) User cancel with changed background/options: no saves, no rebuild,
    //    no side effects, no config change.
    reset_counters();
    struct fixture c;
    fixture_init(&c, root, L"prefs_cancel", base_ini, false);
    before = NULL; before_len = 0;
    CHECK(read_all(c.ini, &before, &before_len), "snapshot cancel INI");
    dlg = open_prefs(&c);
    CHECK(dlg != NULL, "cancel prefs dialog created");
    CheckDlgButton(dlg, IDC_AUTOSTART, BST_UNCHECKED);
    SetDlgItemTextW(dlg, IDC_DIAG_INTERVAL, L"60");
    SetDlgItemTextW(dlg, IDC_BG_SCALE, L"250");
    SetDlgItemTextW(dlg, IDC_BG_PATH, L"C:\\new.png");
    send_cancel(dlg);
    CHECK(g_msgbox_count == 0, "cancel shows no message box");
    CHECK(g_rebuild_calls == 0 && g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "cancel triggers no rebuild/autostart/diag effects");
    CHECK(c.ctx.autostart == 1 && c.ctx.diag_interval_min == 120 &&
          c.ctx.scale_percent == 100 && wcscmp(c.ctx.background_path, L"C:\\old.png") == 0,
          "cancel keeps context unchanged");
    CHECK(file_equals_raw(c.ini, before, before_len), "cancel keeps INI byte-identical");
    cleanup_pref_dialog(dlg);
    free(before);
    fixture_destroy(&c);
}

static void test_diag_update_commands(const wchar_t* root) {
    reset_counters();
    struct fixture f;
    fixture_init(&f, root, L"commands", NULL, false);
    fixture_show(&f);
    // Panel "check update" forwards ID_CHECK_UPDATE_NOW to the main window.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_CHECK_UPDATE, BN_CLICKED), 0);
    CHECK(g_main_cmd_count == 1 && g_main_cmds[0] == ID_CHECK_UPDATE_NOW,
          "panel check-update forwards ID_CHECK_UPDATE_NOW");
    // Preferences "upload now" forwards ID_DIAG_UPLOAD_NOW to the main window.
    HWND dlg = open_prefs(&f);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_DIAG_UPLOAD_NOW, BN_CLICKED), 0);
    CHECK(g_main_cmd_count == 2 && g_main_cmds[1] == ID_DIAG_UPLOAD_NOW,
          "preferences upload-now forwards ID_DIAG_UPLOAD_NOW");
    cleanup_pref_dialog(dlg);
    fixture_destroy(&f);
}

static void test_gdi_user_stability(const wchar_t* root) {
    reset_counters();
    create_list_windows();
    struct fixture f;
    fixture_init(&f, root, L"leak", NULL, false);
    // Warm up fonts/resources once.
    for (int i = 0; i < 5; i++) {
        fixture_show(&f);
        DestroyWindow(f.panel);
        f.panel = CreateDialogParamW(f.ctx.instance, MAKEINTRESOURCEW(IDD_CONTROL_PANEL),
                                     f.main_wnd, dlg_proc, (LPARAM)&f.ctx);
        f.ctx.panel_ctx.panel_hwnd = f.panel;
    }
    DWORD gdi0 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user0 = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    for (int i = 0; i < 100; i++) {
        fixture_show(&f);
        SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
        DestroyWindow(f.panel);
        f.panel = CreateDialogParamW(f.ctx.instance, MAKEINTRESOURCEW(IDD_CONTROL_PANEL),
                                     f.main_wnd, dlg_proc, (LPARAM)&f.ctx);
        f.ctx.panel_ctx.panel_hwnd = f.panel;
    }
    DWORD gdi1 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user1 = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    printf("INFO handles after 100 create/destroy/refresh: GDI %lu->%lu USER %lu->%lu\n",
           gdi0, gdi1, user0, user1);
    CHECK(gdi1 <= gdi0 + 4, "GDI objects do not grow continuously");
    CHECK(user1 <= user0 + 8, "USER objects do not grow continuously");
    fixture_destroy(&f);
    destroy_list_windows();
}

static void test_title_order_close_edges(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini = L"[Config]\r\nAutoStart=1\r\nScale=100\r\n[Extra]\r\nKeep=me\r\n";
    struct fixture f;
    fixture_init(&f, root, L"titles", base_ini, false);
    unsigned char* ini_before = NULL; DWORD ini_len = 0;
    CHECK(read_all(f.ini, &ini_before, &ini_len), "snapshot titles fixture INI");

    HINSTANCE inst = GetModuleHandleW(NULL);
    wchar_t long_cn[256];
    StringCchCopyW(long_cn, ARRAYSIZE(long_cn), L"超长中文标题：");
    for (int i = 0; i < 160 && wcslen(long_cn) + 2 < ARRAYSIZE(long_cn); i++) {
        StringCchCatW(long_cn, ARRAYSIZE(long_cn), L"中文测试");
    }
    g_list_window_count = 0;
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", long_cn,
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"重复标题",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"重复标题",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"第三窗口",
        WS_POPUP | WS_VISIBLE, 10, 10, 50, 20, NULL, NULL, inst, NULL);
    HWND w_long = g_list_windows[0], w_dup1 = g_list_windows[1],
         w_dup2 = g_list_windows[2], w_third = g_list_windows[3];

    fixture_show(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 4, "title fixture lists four fake windows");
    wchar_t item[512] = { 0 };
    SendMessageW(list, LB_GETTEXT, 0, (LPARAM)item);
    CHECK(wcscmp(item, long_cn) == 0, "long Chinese title preserved in list");
    CHECK(SendMessageW(list, LB_GETHORIZONTALEXTENT, 0, 0) > 0, "long Chinese title sets horizontal extent");
    SendMessageW(list, LB_GETTEXT, 1, (LPARAM)item);
    CHECK(wcsstr(item, L"重复标题") != NULL && item[0] == L'[', "duplicate title row 1 text");
    wchar_t dup_item1[512];
    StringCchCopyW(dup_item1, ARRAYSIZE(dup_item1), item);
    SendMessageW(list, LB_GETTEXT, 2, (LPARAM)item);
    CHECK(wcsstr(item, L"重复标题") != NULL && item[0] == L'[' &&
          wcscmp(item, dup_item1) != 0, "duplicate title row 2 text has distinct local prefix");
    CHECK((HWND)SendMessageW(list, LB_GETITEMDATA, 1, 0) == w_dup1 &&
          (HWND)SendMessageW(list, LB_GETITEMDATA, 2, 0) == w_dup2,
          "duplicate titles keep distinct window handles");

    // Selecting the second duplicate arms only that exact window.
    SendMessageW(list, LB_SETCURSEL, 2, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == w_dup2 && g_guard_last_armed != w_dup1,
          "duplicate title row selects its own HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false, "duplicate title protection cancelled");

    // Refresh order change: swap the first two windows, clear old selection,
    // and ensure item data follows the new order (no stale HWND mapping).
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    g_list_windows[0] = w_dup1;
    g_list_windows[1] = w_long;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    SendMessageW(list, LB_GETTEXT, 0, (LPARAM)item);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "order-change refresh clears selection");
    CHECK(IsWindowEnabled(apply) == FALSE, "order-change refresh disables apply");
    CHECK(wcsstr(item, L"重复标题") != NULL &&
          (HWND)SendMessageW(list, LB_GETITEMDATA, 0, 0) == w_dup1 &&
          (HWND)SendMessageW(list, LB_GETITEMDATA, 1, 0) == w_long,
          "order-change refresh updates row titles and HWNDs");
    SendMessageW(list, LB_SETCURSEL, 1, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 2 && g_guard_last_armed == w_long,
          "selection after reorder targets the new row HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);

    // Selected window closes while a same-title sibling still exists: Apply
    // must report closed and must not arm the sibling; refresh removes row.
    int arms_before = g_guard_arm_calls;
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    DestroyWindow(w_dup1);
    int newn = 0;
    for (int i = 0; i < g_list_window_count; i++) {
        if (g_list_windows[i] != NULL && IsWindow(g_list_windows[i])) g_list_windows[newn++] = g_list_windows[i];
    }
    g_list_window_count = newn;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    wchar_t hint[512], closed_sum[256];
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, closed_sum, 256);
    CHECK(g_guard_arm_calls == arms_before && g_guard_last_armed == w_long,
          "closed selection does not arm same-title sibling");
    CHECK(wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(closed_sum, L"所选窗口已关闭，请刷新列表") == 0,
          "closed selection clears and shows refresh hint on second line");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED), (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 3, "closed window removed on refresh");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "closed window refresh clears selection without auto-select");

    // Continuous refresh and close/reopen cycles keep state clean and never
    // persist window titles to INI.
    for (int i = 0; i < 20; i++) {
        SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                     (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
        CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR &&
              IsWindowEnabled(apply) == FALSE, "repeated refresh stays unselected");
        SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        CHECK(IsWindowVisible(f.panel) == FALSE, "repeated close hides panel");
        SendMessageW(f.panel, WM_SHOWWINDOW, TRUE, 0);
        CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR &&
              IsWindowEnabled(apply) == FALSE, "repeated reopen clears selection");
    }
    CHECK(g_wp_calls == 0, "titles/refresh/selection never write configuration");
    CHECK(file_equals_raw(f.ini, ini_before, ini_len), "titles/refresh/selection leave INI byte-identical");
    CHECK(g_guard_arm_calls == arms_before, "refresh/close cycles trigger no additional arm");

    free(ini_before);
    fixture_destroy(&f);
    destroy_list_windows();
    (void)w_dup2; (void)w_third;
}

// ---- real dialog message-loop keyboard tests (#13) ----------------------
static void pump_dialog(HWND dlg, DWORD ms) {
    DWORD end = GetTickCount() + ms;
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) continue;
            if (!IsDialogMessageW(dlg, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if ((LONG)(GetTickCount() - end) >= 0) break;
        Sleep(5);
    }
}

static int focus_id_of(HWND dlg) {
    HWND f = GetFocus();
    if (!f || !IsChild(dlg, f)) return 0;
    return GetDlgCtrlID(f);
}

static void log_keyboard_step(const char* scenario, const char* step, HWND dlg) {
    HWND f = GetFocus();
    HWND apply = GetDlgItem(dlg, IDC_APPLY_CHANGE);
    HWND list = GetDlgItem(dlg, IDC_WINDOWS);
    int id = (f && IsChild(dlg, f)) ? GetDlgCtrlID(f) : 0;
    LRESULT sel = SendMessageW(list, LB_GETCURSEL, 0, 0);
    printf("INFO keyboard scenario=%s step=%s focus_id=%d visible=%d enabled=%d "
           "tabstop=%d apply_enabled=%d sel=%ld\n",
           scenario, step, id,
           (f && IsWindowVisible(f)) ? 1 : 0,
           (f && IsWindowEnabled(f)) ? 1 : 0,
           (f && (GetWindowLongPtrW(f, GWL_STYLE) & WS_TABSTOP)) ? 1 : 0,
           IsWindowEnabled(apply) ? 1 : 0, (long)sel);
}

static void keyboard_shift_state(BYTE* saved, bool pressed) {
    BYTE ks[256];
    GetKeyboardState(saved);
    memcpy(ks, saved, sizeof(ks));
    if (pressed) {
        ks[VK_SHIFT] = 0x80;
        ks[VK_LSHIFT] = 0x80;
    }
    else {
        ks[VK_SHIFT] = 0;
        ks[VK_LSHIFT] = 0;
    }
    SetKeyboardState(ks);
}

static void simulate_key(HWND dlg, UINT vk, bool shift) {
    BYTE saved[256];
    keyboard_shift_state(saved, shift);
    HWND target = GetFocus();
    if (!target || !IsChild(dlg, target)) target = dlg;
    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LPARAM down = 1 | ((LPARAM)scan << 16);
    LPARAM up = down | ((LPARAM)1 << 30) | ((LPARAM)1 << 31);
    PostMessageW(target, WM_KEYDOWN, vk, down);
    pump_dialog(dlg, 50);
    HWND after = GetFocus();
    if (!after || !IsChild(dlg, after)) after = target;
    PostMessageW(after, WM_KEYUP, vk, up);
    pump_dialog(dlg, 30);
    SetKeyboardState(saved);
}

struct tabstop_ctx { HWND dlg; int count; int ids[32]; };
static BOOL CALLBACK collect_tabstops_cb(HWND child, LPARAM lp) {
    struct tabstop_ctx* c = (struct tabstop_ctx*)lp;
    if (!IsWindowVisible(child) || !IsWindowEnabled(child)) return TRUE;
    if ((GetWindowLongPtrW(child, GWL_STYLE) & WS_TABSTOP) == 0) return TRUE;
    if (c->count < (int)(sizeof(c->ids) / sizeof(c->ids[0])))
        c->ids[c->count] = GetDlgCtrlID(child);
    c->count++;
    return TRUE;
}

static int expected_tabstop_count(HWND dlg) {
    struct tabstop_ctx c;
    ZeroMemory(&c, sizeof(c));
    c.dlg = dlg;
    EnumChildWindows(dlg, collect_tabstops_cb, (LPARAM)&c);
    return c.count;
}

static int traverse_tabs(HWND dlg, bool shift, const char* scenario, int out_ids[], int cap) {
    int start = focus_id_of(dlg);
    if (start == 0) {
        log_keyboard_step(scenario, shift ? "shift_tab_start_missing" : "tab_start_missing", dlg);
        return 0;
    }
    int n = 0;
    out_ids[n++] = start;
    for (int step = 1; step <= 24; step++) {
        simulate_key(dlg, VK_TAB, shift);
        char label[32];
        snprintf(label, sizeof(label), "%s_%d", shift ? "shift_tab" : "tab", step);
        log_keyboard_step(scenario, label, dlg);
        HWND f = GetFocus();
        int id = focus_id_of(dlg);
        CHECK(id != 0, "focus stays on a dialog child");
        CHECK(f != NULL && IsWindowVisible(f) && IsWindowEnabled(f),
              "focused control visible and enabled");
        CHECK(f != NULL && (GetWindowLongPtrW(f, GWL_STYLE) & WS_TABSTOP) != 0,
              "focused control is a tabstop");
        if (id == 0) break;
        if (id == start) break;
        bool duplicate = false;
        for (int i = 0; i < n; i++) if (out_ids[i] == id) duplicate = true;
        CHECK(!duplicate, "tab traversal does not revisit before full cycle");
        if (duplicate) break;
        if (n < cap) out_ids[n++] = id;
    }
    return n;
}

static bool ids_contain(const int* ids, int n, int id) {
    for (int i = 0; i < n; i++) if (ids[i] == id) return true;
    return false;
}

static void focus_for_keyboard(HWND dlg, int id) {
    HWND c = GetDlgItem(dlg, id);
    for (int attempt = 0; attempt < 4; attempt++) {
        if (IsIconic(dlg)) ShowWindow(dlg, SW_RESTORE);
        else ShowWindow(dlg, SW_SHOW);
        BringWindowToTop(dlg);
        SetActiveWindow(dlg);
        SetFocus(c);
        pump_dialog(dlg, 40);
        if (GetFocus() == c) break;
    }
}

static void activate_for_input(HWND hwnd) {
    // Keep activation inside this thread's input queue. SetForegroundWindow is
    // subject to the OS foreground lock when tests run from a background
    // terminal; SetActiveWindow + the dialog's own default-focus handling gives
    // deterministic focus without depending on shell foreground state.
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    BringWindowToTop(hwnd);
    SetActiveWindow(hwnd);
}

static void open_panel_keyboard(struct fixture* f) {
    // The production floating window is visible behind the panel; show it too
    // so foreground activation and dialog focus match the real window chain.
    ShowWindow(f->main_wnd, SW_SHOW);
    SetForegroundWindow(f->main_wnd);
    pump_dialog(f->main_wnd, 30);
    activate_for_input(f->panel);
    pump_dialog(f->panel, 120);
}

static void check_tab_cycle(HWND dlg, const char* scenario, bool expect_apply) {
    int forward[32], reverse[32];
    focus_for_keyboard(dlg, IDC_REFRESH);
    log_keyboard_step(scenario, "start", dlg);
    CHECK(focus_id_of(dlg) == IDC_REFRESH, "refresh receives initial keyboard focus");
    int nf = traverse_tabs(dlg, false, scenario, forward, 32);
    int expected = expected_tabstop_count(dlg);
    printf("INFO keyboard scenario=%s forward_count=%d expected_tabstops=%d\n",
           scenario, nf, expected);
    CHECK(nf == expected && nf > 0, "forward Tab visits every enabled tabstop once");
    CHECK(ids_contain(forward, nf, IDC_REFRESH) && ids_contain(forward, nf, IDC_WINDOWS) &&
          ids_contain(forward, nf, IDC_SETTINGS) && ids_contain(forward, nf, IDC_CHECK_UPDATE),
          "Tab reaches refresh/list/settings/update buttons");
    if (expect_apply) {
        CHECK(ids_contain(forward, nf, IDC_APPLY_CHANGE),
              "selected state exposes enabled apply button to Tab navigation");
    }
    else {
        CHECK(!ids_contain(forward, nf, IDC_APPLY_CHANGE),
              "disabled apply button is skipped by Tab navigation");
    }

    focus_for_keyboard(dlg, IDC_REFRESH);
    int nr = traverse_tabs(dlg, true, scenario, reverse, 32);
    CHECK(nr == nf, "Shift+Tab cycle has same number of enabled tabstops");
    bool reverse_ok = (nr == nf);
    if (reverse_ok) {
        for (int i = 0; i < nf; i++) {
            int expect = forward[(nf - i) % nf];
            if (reverse[i] != expect) reverse_ok = false;
        }
    }
    CHECK(reverse_ok, "Shift+Tab visits the same controls in reverse order");
}

static void test_keyboard_message_loop(const wchar_t* root) {
    // ---- Scenario A: empty list ----
    reset_counters();
    g_list_window_count = 0;
    struct fixture f;
    fixture_init(&f, root, L"keys_empty", NULL, false);
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    CHECK(IsWindowVisible(f.panel) != FALSE, "keyboard empty panel visible");
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0, "keyboard empty list count 0");
    CHECK(IsWindowEnabled(apply) == FALSE, "keyboard empty apply disabled");
    log_keyboard_step("empty", "default_focus_after_show", f.panel);
    CHECK(focus_id_of(f.panel) == IDC_REFRESH,
          "empty panel default focus is refresh without manual SetFocus");
    check_tab_cycle(f.panel, "empty", false);

    // Space on a focused enabled button activates through the real message loop.
    focus_for_keyboard(f.panel, IDC_CHECK_UPDATE);
    int before_cmds = g_main_cmd_count;
    simulate_key(f.panel, VK_SPACE, false);
    log_keyboard_step("empty", "space_check_update", f.panel);
    CHECK(g_main_cmd_count == before_cmds + 1 && g_main_cmds[before_cmds] == ID_CHECK_UPDATE_NOW,
          "Space activates focused update button via message loop");
    // Enter must not apply; with empty list there is nothing to arm.
    focus_for_keyboard(f.panel, IDC_REFRESH);
    simulate_key(f.panel, VK_RETURN, false);
    CHECK(g_guard_arm_calls == 0, "Enter with empty list does not apply");
    // Esc closes/hides, reopening refreshes and keeps empty state.
    simulate_key(f.panel, VK_ESCAPE, false);
    CHECK(IsWindowVisible(f.panel) == FALSE && IsWindow(f.panel) != FALSE, "Esc hides empty panel");
    ShowWindow(f.panel, SW_SHOW);
    SetForegroundWindow(f.panel);
    pump_dialog(f.panel, 120);
    wchar_t text[512], sum[256];
    get_item_text(f.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(IsWindowVisible(f.panel) != FALSE && IsWindowEnabled(apply) == FALSE,
          "empty panel reopens with apply disabled");
    CHECK(wcscmp(text, L"暂无可选窗口") == 0 &&
          wcscmp(sum, L"打开窗口后，请刷新列表") == 0, "empty reopen two-line hint accurate");
    fixture_destroy(&f);

    // ---- Scenario B: windows present, no selection ----
    reset_counters();
    create_list_windows();
    struct fixture u;
    fixture_init(&u, root, L"keys_unselected", NULL, false);
    open_panel_keyboard(&u);
    list = GetDlgItem(u.panel, IDC_WINDOWS);
    apply = GetDlgItem(u.panel, IDC_APPLY_CHANGE);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 4, "keyboard unselected list populated");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "keyboard unselected no default selection");
    CHECK(IsWindowEnabled(apply) == FALSE, "keyboard unselected apply disabled");
    log_keyboard_step("unselected", "default_focus_after_show", u.panel);
    CHECK(focus_id_of(u.panel) == IDC_REFRESH,
          "unselected panel default focus is refresh without manual SetFocus");
    check_tab_cycle(u.panel, "unselected", false);

    focus_for_keyboard(u.panel, IDC_CHECK_UPDATE);
    before_cmds = g_main_cmd_count;
    simulate_key(u.panel, VK_SPACE, false);
    CHECK(g_main_cmd_count == before_cmds + 1 && g_main_cmds[before_cmds] == ID_CHECK_UPDATE_NOW,
          "Space works with unselected list");
    // Enter on focused list must not arm or change selection.
    focus_for_keyboard(u.panel, IDC_WINDOWS);
    simulate_key(u.panel, VK_RETURN, false);
    CHECK(g_guard_arm_calls == 0 && SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR,
          "Enter on unselected list does not apply or select");
    // Double-click on list must not apply.
    SendMessageW(list, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(4, 4));
    pump_dialog(u.panel, 40);
    CHECK(g_guard_arm_calls == 0 && SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR,
          "double-click on unselected list does not apply");
    simulate_key(u.panel, VK_ESCAPE, false);
    CHECK(IsWindowVisible(u.panel) == FALSE, "Esc hides unselected panel");
    activate_for_input(u.panel);
    pump_dialog(u.panel, 120);
    log_keyboard_step("unselected", "default_focus_after_reopen", u.panel);
    {
        HWND rf = GetFocus();
        CHECK(rf != NULL && IsChild(u.panel, rf) && IsWindowVisible(rf) && IsWindowEnabled(rf) &&
              (GetWindowLongPtrW(rf, GWL_STYLE) & WS_TABSTOP) != 0,
              "unselected reopened panel focuses a visible enabled tabstop");
    }
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "unselected panel reopens without selection");
    fixture_destroy(&u);
    destroy_list_windows();

    // ---- Scenario C: selected row, apply enabled ----
    reset_counters();
    create_list_windows();
    struct fixture s;
    fixture_init(&s, root, L"keys_selected", NULL, false);
    open_panel_keyboard(&s);
    list = GetDlgItem(s.panel, IDC_WINDOWS);
    apply = GetDlgItem(s.panel, IDC_APPLY_CHANGE);
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(s.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    pump_dialog(s.panel, 40);
    CHECK(IsWindowEnabled(apply) == TRUE, "keyboard selected apply enabled");
    log_keyboard_step("selected", "default_focus_after_show", s.panel);
    CHECK(focus_id_of(s.panel) == IDC_REFRESH,
          "selected panel default focus is refresh without manual SetFocus");
    check_tab_cycle(s.panel, "selected", true);

    // Space on focused apply toggles arm/disarm via the real message loop.
    focus_for_keyboard(s.panel, IDC_REFRESH);
    bool reached_apply = false;
    for (int i = 0; i < 12; i++) {
        simulate_key(s.panel, VK_TAB, false);
        char step[24];
        snprintf(step, sizeof(step), "tab_to_apply_%d", i + 1);
        log_keyboard_step("selected", step, s.panel);
        CHECK(focus_id_of(s.panel) != IDC_APPLY_CHANGE || IsWindowEnabled(apply) != FALSE,
              "disabled apply is never focused");
        if (focus_id_of(s.panel) == IDC_APPLY_CHANGE) { reached_apply = true; break; }
    }
    CHECK(reached_apply, "Tab reaches enabled apply button");
    if (reached_apply) {
        simulate_key(s.panel, VK_SPACE, false);
        log_keyboard_step("selected", "space_apply_arm", s.panel);
        CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == g_list_windows[0] &&
              g_guard_armed == true, "Space on apply arms the selected window");
        wchar_t btn[64];
        get_item_text(s.panel, IDC_APPLY_CHANGE, btn, 64);
        CHECK(wcscmp(btn, L"取消保护") == 0, "Space arm updates apply button text");
        simulate_key(s.panel, VK_SPACE, false);
        log_keyboard_step("selected", "space_apply_disarm", s.panel);
        CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false,
              "Space on focused apply again cancels protection");
    }
    // Enter on list and on focused apply must not arm.
    focus_for_keyboard(s.panel, IDC_WINDOWS);
    simulate_key(s.panel, VK_RETURN, false);
    CHECK(g_guard_arm_calls == 1 && SendMessageW(list, LB_GETCURSEL, 0, 0) == 0,
          "Enter on selected list does not apply or change selection");
    focus_for_keyboard(s.panel, IDC_REFRESH);
    // Navigate to apply then Enter (if reachable) - must not arm.
    focus_for_keyboard(s.panel, IDC_REFRESH);
    for (int i = 0; i < 12 && focus_id_of(s.panel) != IDC_APPLY_CHANGE; i++)
        simulate_key(s.panel, VK_TAB, false);
    if (focus_id_of(s.panel) == IDC_APPLY_CHANGE) {
        simulate_key(s.panel, VK_RETURN, false);
        CHECK(g_guard_arm_calls == 1, "Enter on apply button does not arm");
    }
    // Double-click on selected list must not apply.
    SendMessageW(list, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(4, 4));
    pump_dialog(s.panel, 40);
    CHECK(g_guard_arm_calls == 1 && SendMessageW(list, LB_GETCURSEL, 0, 0) == 0,
          "double-click on selected list does not apply");

    // Esc closes/hides and reopening clears selection/apply state.
    simulate_key(s.panel, VK_ESCAPE, false);
    CHECK(IsWindowVisible(s.panel) == FALSE && IsWindow(s.panel) != FALSE,
          "Esc hides selected panel");
    activate_for_input(s.panel);
    pump_dialog(s.panel, 120);
    log_keyboard_step("selected", "default_focus_after_reopen", s.panel);
    {
        HWND rf = GetFocus();
        CHECK(rf != NULL && IsChild(s.panel, rf) && IsWindowVisible(rf) && IsWindowEnabled(rf) &&
              (GetWindowLongPtrW(rf, GWL_STYLE) & WS_TABSTOP) != 0,
              "selected reopened panel focuses a visible enabled tabstop");
        CHECK(focus_id_of(s.panel) != IDC_APPLY_CHANGE || IsWindowEnabled(apply) != FALSE,
              "selected reopened panel never focuses disabled apply");
    }
    get_item_text(s.panel, IDC_SCOPE_HINT, text, 512);
    get_item_text(s.panel, IDC_SUMMARY_HINT, sum, 256);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "selected panel reopens with selection cleared and apply disabled");
    CHECK(wcscmp(text, L"尚未选择窗口") == 0 &&
          wcscmp(sum, L"选择窗口后点击应用") == 0,
          "selected reopen two-line hint resets");

    // Hide/reopen while the apply button owns focus: selection is cleared and
    // focus must not remain on the now-disabled apply control.
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(s.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    pump_dialog(s.panel, 40);
    CHECK(IsWindowEnabled(apply) == TRUE, "re-selected apply is enabled before hide");
    focus_for_keyboard(s.panel, IDC_REFRESH);
    for (int i = 0; i < 8 && focus_id_of(s.panel) != IDC_APPLY_CHANGE; i++)
        simulate_key(s.panel, VK_TAB, false);
    CHECK(focus_id_of(s.panel) == IDC_APPLY_CHANGE, "apply owns focus before hide");
    simulate_key(s.panel, VK_ESCAPE, false);
    CHECK(IsWindowVisible(s.panel) == FALSE, "Esc while apply focused hides panel");
    activate_for_input(s.panel);
    pump_dialog(s.panel, 120);
    log_keyboard_step("selected", "focus_after_apply_hide_reopen", s.panel);
    {
        HWND rf = GetFocus();
        CHECK(rf != NULL && IsChild(s.panel, rf) && IsWindowVisible(rf) && IsWindowEnabled(rf) &&
              (GetWindowLongPtrW(rf, GWL_STYLE) & WS_TABSTOP) != 0,
              "reopen after hiding on apply focuses visible enabled tabstop");
        CHECK(IsWindowEnabled(apply) == FALSE && focus_id_of(s.panel) != IDC_APPLY_CHANGE,
              "reopen after hiding on apply does not focus disabled apply");
    }
    fixture_destroy(&s);
    destroy_list_windows();
}

// ---- fourth-round P0 tests: duplicate identity, stale selection, feedback ----
static HWND create_fake_popup(const wchar_t* title, int x, int y,
                              DWORD pid, const wchar_t* exe) {
    HWND h = CreateWindowExW(0, L"STATIC", title, WS_POPUP | WS_VISIBLE,
                             x, y, 80, 30, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (h != NULL) set_fake_app(h, pid, exe);
    return h;
}

static int find_row_by_hwnd(HWND list, HWND target) {
    int count = (int)SendMessageW(list, LB_GETCOUNT, 0, 0);
    for (int i = 0; i < count; i++) {
        if ((HWND)SendMessageW(list, LB_GETITEMDATA, i, 0) == target) return i;
    }
    return -1;
}

static void test_duplicate_window_identity(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini = L"[Config]\r\nAutoStart=1\r\nScale=100\r\n[Extra]\r\nKeep=me\r\n";
    struct fixture f;
    fixture_init(&f, root, L"dup_identity", base_ini, false);
    unsigned char* ini_before = NULL; DWORD ini_len = 0;
    CHECK(read_all(f.ini, &ini_before, &ini_len), "snapshot duplicate identity INI");

    wchar_t long_cn[300];
    StringCchCopyW(long_cn, ARRAYSIZE(long_cn), L"超长中文重复标题：");
    for (int i = 0; i < 15 && wcslen(long_cn) + 6 < ARRAYSIZE(long_cn); i++)
        StringCchCatW(long_cn, ARRAYSIZE(long_cn), L"中文测试");

    g_list_window_count = 0;
    HWND same1 = create_fake_popup(L"同名窗口", 100, 100, 4201, L"示例应用A.exe");
    HWND same2 = create_fake_popup(L"同名窗口", 420, 100, 4201, L"示例应用A.exe");
    HWND diff_a = create_fake_popup(L"跨应用同名", 100, 240, 4201, L"示例应用A.exe");
    HWND diff_b = create_fake_popup(L"跨应用同名", 100, 240, 4202, L"示例应用B.exe");
    HWND fb1 = create_fake_popup(L"完全重合", 200, 320, 4201, L"示例应用A.exe");
    HWND fb2 = create_fake_popup(L"完全重合", 200, 320, 4201, L"示例应用A.exe");
    HWND long1 = create_fake_popup(long_cn, 500, 400, 4202, L"示例应用B.exe");
    HWND long2 = create_fake_popup(long_cn, 700, 400, 4202, L"示例应用B.exe");
    g_list_windows[g_list_window_count++] = same1;
    g_list_windows[g_list_window_count++] = same2;
    g_list_windows[g_list_window_count++] = diff_a;
    g_list_windows[g_list_window_count++] = diff_b;
    g_list_windows[g_list_window_count++] = fb1;
    g_list_windows[g_list_window_count++] = fb2;
    g_list_windows[g_list_window_count++] = long1;
    g_list_windows[g_list_window_count++] = long2;

    fixture_show(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 8, "duplicate identity lists all eight fake windows");
    wchar_t s1[1024], s2[1024], da[1024], db[1024], f1[1024], f2[1024], l1[1024], l2[1024];
    int r_same1 = find_row_by_hwnd(list, same1), r_same2 = find_row_by_hwnd(list, same2);
    int r_diff_a = find_row_by_hwnd(list, diff_a), r_diff_b = find_row_by_hwnd(list, diff_b);
    int r_fb1 = find_row_by_hwnd(list, fb1), r_fb2 = find_row_by_hwnd(list, fb2);
    int r_long1 = find_row_by_hwnd(list, long1), r_long2 = find_row_by_hwnd(list, long2);
    CHECK(r_same1 >= 0 && r_same2 >= 0 && r_diff_a >= 0 && r_diff_b >= 0 &&
          r_fb1 >= 0 && r_fb2 >= 0 && r_long1 >= 0 && r_long2 >= 0,
          "all fake windows map to list rows");
    SendMessageW(list, LB_GETTEXT, r_same1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, r_same2, (LPARAM)s2);
    SendMessageW(list, LB_GETTEXT, r_diff_a, (LPARAM)da);
    SendMessageW(list, LB_GETTEXT, r_diff_b, (LPARAM)db);
    SendMessageW(list, LB_GETTEXT, r_fb1, (LPARAM)f1);
    SendMessageW(list, LB_GETTEXT, r_fb2, (LPARAM)f2);
    SendMessageW(list, LB_GETTEXT, r_long1, (LPARAM)l1);
    SendMessageW(list, LB_GETTEXT, r_long2, (LPARAM)l2);

    CHECK(s1[0] == L'[' && s2[0] == L'[' && wcscmp(s1, s2) != 0,
          "same-app same-title rows start with distinct local prefixes");
    CHECK(wcsstr(s1, L"示例应用A.exe") != NULL && wcsstr(s1, L"位置 100,100") != NULL &&
          wcsstr(s2, L"示例应用A.exe") != NULL && wcsstr(s2, L"位置 420,100") != NULL,
          "same-app duplicate rows are distinguishable by application and position");
    CHECK(wcsstr(s1, L"同名窗口") != NULL && wcsstr(s2, L"同名窗口") != NULL,
          "same-app duplicate rows preserve original title");
    CHECK(da[0] == L'[' && db[0] == L'[' && wcscmp(da, db) != 0 &&
          wcsstr(da, L"示例应用A.exe") != NULL && wcsstr(db, L"示例应用B.exe") != NULL &&
          wcsstr(da, L"跨应用同名") != NULL && wcsstr(db, L"跨应用同名") != NULL,
          "different-app duplicate rows are distinguished by application name");
    CHECK(f1[0] == L'[' && f2[0] == L'[' && wcscmp(f1, f2) != 0 &&
          wcsstr(f1, L"列表 #") != NULL && wcsstr(f2, L"列表 #") != NULL,
          "same-app same-position duplicates get current-list index suffix");
    CHECK(l1[0] == L'[' && l2[0] == L'[' && wcscmp(l1, l2) != 0 &&
          wcsstr(l1, long_cn) != NULL && wcsstr(l2, long_cn) != NULL &&
          wcsstr(l1, L"位置 500,400") != NULL && wcsstr(l2, L"位置 700,400") != NULL,
          "long Chinese duplicate prefix stays visible before preserved full title");
    CHECK(SendMessageW(list, LB_GETHORIZONTALEXTENT, 0, 0) > 0,
          "duplicate long labels set horizontal extent");

    // Select the second same-title row; the callback must receive only its HWND.
    SendMessageW(list, LB_SETCURSEL, r_same2, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == same2 && g_guard_last_armed != same1,
          "selecting second duplicate row targets exactly the second HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 1, "duplicate identity protection cancelled once");

    // Order change: swap the two same-title windows; labels and item data follow.
    g_list_windows[0] = same2;
    g_list_windows[1] = same1;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR &&
          IsWindowEnabled(apply) == FALSE, "reorder refresh clears selection and disables apply");
    int r_new_same1 = find_row_by_hwnd(list, same1);
    int r_new_same2 = find_row_by_hwnd(list, same2);
    SendMessageW(list, LB_GETTEXT, r_new_same1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, r_new_same2, (LPARAM)s2);
    CHECK(r_new_same1 >= 0 && r_new_same2 >= 0 && wcsstr(s1, L"位置 100,100") != NULL &&
          wcsstr(s2, L"位置 420,100") != NULL,
          "reordered duplicate rows keep position identity attached to HWND");
    SendMessageW(list, LB_SETCURSEL, r_new_same1, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 2 && g_guard_last_armed == same1,
          "after reorder selected row targets its own HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);

    // Indistinguishable fallback rows still select independently.
    SendMessageW(list, LB_SETCURSEL, r_fb2, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 3 && g_guard_last_armed == fb2 && g_guard_last_armed != fb1,
          "fallback list-index rows still operate by stored HWND");

    CHECK(g_wp_calls == 0, "duplicate labels/positions never write configuration");
    CHECK(file_equals_raw(f.ini, ini_before, ini_len),
          "duplicate labels/positions leave INI byte-identical");
    CHECK(g_tel_event_calls == 0, "duplicate labels/positions emit no local telemetry events");
    free(ini_before);
    fixture_destroy(&f);
    destroy_list_windows();
}

static void select_row_and_notify(struct fixture* f, HWND list, int row) {
    SendMessageW(list, LB_SETCURSEL, row, 0);
    SendMessageW(f->panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
}

static void test_selection_staleness(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini = L"[Config]\r\nAutoStart=1\r\nScale=100\r\n[Extra]\r\nKeep=me\r\n";
    g_list_window_count = 0;
    HWND wa = create_fake_popup(L"突发关闭", 40, 40, 4301, L"示例应用A.exe");
    HWND wb = create_fake_popup(L"稍后关闭", 240, 40, 4301, L"示例应用A.exe");
    HWND wc = create_fake_popup(L"保留候选", 40, 140, 4302, L"示例应用B.exe");
    HWND wd = create_fake_popup(L"未选关闭", 240, 140, 4302, L"示例应用B.exe");
    HWND we = create_fake_popup(L"重排候选", 440, 140, 4303, L"示例应用C.exe");
    g_list_windows[g_list_window_count++] = wa;
    g_list_windows[g_list_window_count++] = wb;
    g_list_windows[g_list_window_count++] = wc;
    g_list_windows[g_list_window_count++] = wd;
    g_list_windows[g_list_window_count++] = we;

    struct fixture f;
    fixture_init(&f, root, L"stale_selection", base_ini, false);
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t hint[512], stale_sum[256];
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 5, "stale fixture lists five windows");

    // Selected window closes; direct Apply must clear the stale selection and
    // keep zero callbacks, and focus must move off a now-disabled control.
    int r_wa = find_row_by_hwnd(list, wa);
    select_row_and_notify(&f, list, r_wa);
    CHECK(IsWindowEnabled(apply) == TRUE, "selected window enables apply before close");
    focus_for_keyboard(f.panel, IDC_APPLY_CHANGE);
    CHECK(focus_id_of(f.panel) == IDC_APPLY_CHANGE, "apply owns focus before target closes");
    DestroyWindow(wa);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 80);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, stale_sum, 256);
    CHECK(g_guard_arm_calls == 0 && g_guard_disarm_calls == 0,
          "closed selected target triggers zero guard callbacks");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR, "closed selected target clears selection");
    CHECK(IsWindowEnabled(apply) == FALSE, "closed selected target disables apply");
    CHECK(wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(stale_sum, L"所选窗口已关闭，请刷新列表") == 0,
          "closed selected target explains refresh on second line after clearing");
    {
        HWND rf = GetFocus();
        CHECK(rf != NULL && IsChild(f.panel, rf) && IsWindowVisible(rf) && IsWindowEnabled(rf) &&
              (GetWindowLongPtrW(rf, GWL_STYLE) & WS_TABSTOP) != 0,
              "stale-selection clear keeps valid keyboard focus");
    }

    // A stale selection also clears proactively on panel update.
    int r_wb = find_row_by_hwnd(list, wb);
    select_row_and_notify(&f, list, r_wb);
    DestroyWindow(wb);
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    pump_dialog(f.panel, 80);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, stale_sum, 256);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(stale_sum, L"所选窗口已关闭，请刷新列表") == 0,
          "panel update clears stale selection then disables apply");
    CHECK(g_guard_arm_calls == 0, "stale panel update triggers zero callbacks");

    // Closing an unselected window must not clear the still-valid selection.
    int r_wc = find_row_by_hwnd(list, wc);
    select_row_and_notify(&f, list, r_wc);
    DestroyWindow(wd);
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    pump_dialog(f.panel, 50);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == r_wc && IsWindowEnabled(apply) == TRUE,
          "unselected close keeps valid selection and apply enabled");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == wc,
          "valid selection still applies its own HWND after unselected close");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 1, "valid selection cancels once");

    // Reorder + refresh clears selection; direct command cannot misoperate.
    int r_we = find_row_by_hwnd(list, we);
    select_row_and_notify(&f, list, r_wc);
    int idx_wc = 0, idx_we = 0;
    for (int i = 0; i < g_list_window_count; i++) {
        if (g_list_windows[i] == wc) idx_wc = i;
        if (g_list_windows[i] == we) idx_we = i;
    }
    g_list_windows[idx_wc] = we;
    g_list_windows[idx_we] = wc;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "reorder refresh clears selection and disables apply");
    CHECK(find_row_by_hwnd(list, wc) >= 0 && find_row_by_hwnd(list, we) >= 0 &&
          find_row_by_hwnd(list, wc) != r_wc,
          "reorder refresh updates row mapping");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1, "direct apply after reorder has zero callbacks");
    (void)r_we;

    // Continuous refresh, hide/reopen cycles stay clean with valid focus.
    for (int i = 0; i < 30; i++) {
        SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                     (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
        CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
              "continuous refresh stays unselected");
        SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        activate_for_input(f.panel);
        pump_dialog(f.panel, 20);
        HWND rf = GetFocus();
        CHECK(IsWindowVisible(f.panel) != FALSE && rf != NULL && IsChild(f.panel, rf) &&
              IsWindowVisible(rf) && IsWindowEnabled(rf) &&
              (GetWindowLongPtrW(rf, GWL_STYLE) & WS_TABSTOP) != 0,
              "rapid hide/reopen keeps visible enabled tabstop focus");
    }
    CHECK(g_guard_arm_calls == 1, "refresh/reopen loop triggers no extra arm");

    // Empty list direct command is a no-op.
    DestroyWindow(wc); DestroyWindow(we);
    g_list_window_count = 0;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0 && IsWindowEnabled(apply) == FALSE &&
          g_guard_arm_calls == 1,
          "empty list direct apply is a no-op");
    fixture_destroy(&f);
    destroy_list_windows();
}

static void log_sanitize(wchar_t* dst, size_t cap, const wchar_t* src) {
    size_t n = 0;
    if (cap == 0) return;
    if (src == NULL) src = L"";
    for (; *src != L'\0' && n + 1 < cap; src++) {
        wchar_t ch = *src;
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
        dst[n++] = ch;
    }
    dst[n] = L'\0';
}

static void log_to_utf8(char* dst, int cap, const wchar_t* src) {
    if (cap <= 0) return;
    if (src == NULL) src = L"";
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL);
    if (n <= 0) dst[0] = '\0';
}

static void log_operation_step(const char* step, struct fixture* f, HWND list, HWND apply) {
    wchar_t status[1024], hint[512], btn[64];
    wchar_t clean_status[1024], clean_hint[512], clean_btn[64], clean_tray[128];
    char utf_status[4096], utf_hint[2048], utf_btn[256], utf_tray[512];
    get_item_text(f->panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f->panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f->panel, IDC_APPLY_CHANGE, btn, 64);
    log_sanitize(clean_status, ARRAYSIZE(clean_status), status);
    log_sanitize(clean_hint, ARRAYSIZE(clean_hint), hint);
    log_sanitize(clean_btn, ARRAYSIZE(clean_btn), btn);
    log_sanitize(clean_tray, ARRAYSIZE(clean_tray), g_tray_tip);
    log_to_utf8(utf_status, ARRAYSIZE(utf_status), clean_status);
    log_to_utf8(utf_hint, ARRAYSIZE(utf_hint), clean_hint);
    log_to_utf8(utf_btn, ARRAYSIZE(utf_btn), clean_btn);
    log_to_utf8(utf_tray, ARRAYSIZE(utf_tray), clean_tray);
    printf("INFO operation step=%s status=[%s] button=[%s] hint=[%s] tray=[%s] "
           "sel=%ld arm_calls=%d disarm_calls=%d\n",
           step, utf_status, utf_btn, utf_hint, utf_tray,
           (long)SendMessageW(list, LB_GETCURSEL, 0, 0),
           g_guard_arm_calls, g_guard_disarm_calls);
}

static void test_operation_status_feedback(const wchar_t* root) {
    reset_counters();
    g_list_window_count = 0;
    HWND wa = create_fake_popup(L"窗口 A", 60, 60, 4401, L"示例应用A.exe");
    HWND wb = create_fake_popup(L"窗口 B", 260, 60, 4402, L"示例应用B.exe");
    g_list_windows[g_list_window_count++] = wa;
    g_list_windows[g_list_window_count++] = wb;

    struct fixture f;
    fixture_init(&f, root, L"op_status", NULL, false);
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t status[1024], hint[512], btn[64], op_sum[256];
    int r_a = find_row_by_hwnd(list, wa), r_b = find_row_by_hwnd(list, wb);

    notify_refresh_status(&f.ctx);
    log_operation_step("initial", &f, list, apply);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(op_sum, L"选择窗口后点击应用") == 0 &&
          wcsstr(status, L"当前操作") == NULL,
          "initial panel follows two-line no-selection contract");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 未开启保护") == 0, "initial tray tip is not started");
    CHECK(IsWindowEnabled(apply) == FALSE && g_guard_arm_calls == 0,
          "initial state has apply disabled and zero callbacks");

    // Select A only: selection itself executes nothing and keeps not-started.
    select_row_and_notify(&f, list, r_a);
    pump_dialog(f.panel, 30);
    log_operation_step("select_a", &f, list, apply);
    CHECK(g_guard_arm_calls == 0 && g_guard_disarm_calls == 0,
          "selecting a row executes no operation");
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(wcscmp(hint, L"此窗口尚未应用") == 0 &&
          wcscmp(op_sum, L"点击“应用”保护此窗口") == 0,
          "selection change keeps operation result separate");

    // Apply A: pending worker status must show processing, never success.
    g_status_snapshot.active = 1; g_status_snapshot.ok = 0; g_status_snapshot.fail = 0;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    log_operation_step("a_applying", &f, list, apply);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == wa,
          "apply A invokes guard callback once for A");
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 && wcscmp(op_sum, L"请稍候") == 0 &&
          wcsstr(status, L"成功") == NULL,
          "pending status is processing and does not show success");
    CHECK(wcsstr(g_tray_tip, L"正在应用保护") != NULL, "pending tray tip is applying");

    // Worker reports success for A while A is the selected row.
    g_status_snapshot.ok = 1; g_status_snapshot.fail = 0; g_status_snapshot.pending = 0;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    log_operation_step("a_success", &f, list, apply);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 && wcsstr(op_sum, L"已应用 1 个") != NULL,
          "success first line describes the actually protected selected window");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1") == 0,
          "success tray tip gives global applied count");

    // Only select B: A's success stays in roster summary but B first line is neutral.
    select_row_and_notify(&f, list, r_b);
    pump_dialog(f.panel, 30);
    log_operation_step("select_b_after_a_success", &f, list, apply);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(g_guard_arm_calls == 1 && g_guard_disarm_calls == 0,
          "selecting B after A success makes no callbacks");
    CHECK(wcscmp(hint, L"此窗口尚未应用") == 0 && wcsstr(op_sum, L"已应用 1 个") != NULL,
          "B selection stays neutral while roster summary keeps A applied");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1") == 0, "tray tip keeps global count");
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(wcscmp(btn, L"应用") == 0, "B selected while A protected shows Apply button");

    // B apply fails: failure is actionable and must not fall back to A success.
    g_reject_arm = true;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    log_operation_step("b_failed", &f, list, apply);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(g_guard_arm_calls == 2 && g_guard_armed == true && g_guard_target == wa,
          "failed B attempt leaves prior A target unchanged");
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL && wcsstr(status, L"无法保护所选窗口") != NULL,
          "B failure first line and detail reason are shown without A success text");
    CHECK(wcsstr(op_sum, L"已应用 1 个") != NULL,
          "roster summary keeps A applied while B attempt failed");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，失败 1") == 0,
          "tray tip is global and keeps B rejection failure alongside applied count");
    g_reject_arm = false;

    // A late status message arriving while failure is pinned must not restore success.
    PostMessageW(f.main_wnd, WM_JYB_STATUS, 0, 0);
    pump_dialog(f.panel, 40);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL,
          "late status message cannot overwrite pinned B failure with A success");

    // Cancel A: stopped state wins even with stale success snapshot and a queued
    // late status message. Reopen keeps stopped and cannot be flipped to success.
    select_row_and_notify(&f, list, r_a);
    pump_dialog(f.panel, 20);
    PostMessageW(f.main_wnd, WM_JYB_STATUS, 0, 0);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 80);
    log_operation_step("a_cancelled_late", &f, list, apply);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false, "A cancel disarms once");
    CHECK(wcscmp(hint, L"已停止") == 0 && wcsstr(op_sum, L"已应用") == NULL,
          "cancel shows stopped and no stale applied summary");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0, "cancelled tray tip is stopped");

    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; // stale old snapshot remains
    notify_refresh_status(&f.ctx);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
    activate_for_input(f.panel);
    pump_dialog(f.panel, 100);
    log_operation_step("reopen_stopped", &f, list, apply);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "reopen after cancel clears selection and disables apply");
    CHECK(wcscmp(hint, L"尚未选择窗口") == 0 && wcsstr(op_sum, L"已应用") == NULL,
          "reopen after cancel shows no-selection copy without stale applied summary");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "reopen after cancel keeps stopped tray tip");

    // A new explicit attempt clears failure/stopped and may become success.
    select_row_and_notify(&f, list, r_b);
    g_status_snapshot.active = 1; g_status_snapshot.ok = 0; g_status_snapshot.fail = 0;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    CHECK(g_guard_arm_calls == 3 && g_guard_last_armed == wb &&
          wcscmp(hint, L"正在应用，请稍候") == 0,
          "new B attempt starts processing and clears prior failure/stopped");
    g_status_snapshot.ok = 1; g_status_snapshot.pending = 0;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, op_sum, 256);
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 && wcsstr(op_sum, L"已应用 1 个") != NULL,
          "B becomes success only after explicit success status");

    fixture_destroy(&f);
    destroy_list_windows();
}

// ---- fifth-round P0 matrix: single-window state consistency -------------
static const char* matrix_code(HWND h, HWND a, HWND b, HWND c) {
    if (h == NULL) return "-";
    if (h == a) return "A";
    if (h == b) return "B";
    if (h == c) return "C";
    return "?";
}

static void log_matrix_step(const char* step, struct fixture* f, HWND list, HWND apply,
                            HWND wa, HWND wb, HWND wc) {
    wchar_t status[1024], hint[512], btn[64];
    wchar_t clean_status[1024], clean_hint[512], clean_btn[64], clean_tray[128];
    char utf_status[4096], utf_hint[2048], utf_btn[256], utf_tray[512];
    struct notify_view view;
    HWND selected = selected_window(f->panel);
    get_item_text(f->panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f->panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f->panel, IDC_APPLY_CHANGE, btn, 64);
    log_sanitize(clean_status, ARRAYSIZE(clean_status), status);
    log_sanitize(clean_hint, ARRAYSIZE(clean_hint), hint);
    log_sanitize(clean_btn, ARRAYSIZE(clean_btn), btn);
    log_sanitize(clean_tray, ARRAYSIZE(clean_tray), g_tray_tip);
    log_to_utf8(utf_status, ARRAYSIZE(utf_status), clean_status);
    log_to_utf8(utf_hint, ARRAYSIZE(utf_hint), clean_hint);
    log_to_utf8(utf_btn, ARRAYSIZE(utf_btn), clean_btn);
    log_to_utf8(utf_tray, ARRAYSIZE(utf_tray), clean_tray);
    notify_get_view(&f->ctx, selected, &view);
    printf("INFO matrix step=%s status=[%s] button=[%s] hint=[%s] tray=[%s] "
           "selected=%s effective=%s pending=%s last_failed=%s state=%d "
           "arm_calls=%d disarm_calls=%d\n",
           step, utf_status, utf_btn, utf_hint, utf_tray,
           matrix_code(selected, wa, wb, wc),
           matrix_code(view.effective_hwnd, wa, wb, wc),
           matrix_code(view.pending_hwnd, wa, wb, wc),
           matrix_code(view.last_failure_hwnd, wa, wb, wc),
           view.state, g_guard_arm_calls, g_guard_disarm_calls);
}

static void test_round5_state_matrix(const wchar_t* root) {
    reset_counters();
    g_list_window_count = 0;
    HWND wa = create_fake_popup(L"窗口 A", 60, 60, 4501, L"示例应用A.exe");
    HWND wb = create_fake_popup(L"窗口 B", 260, 60, 4502, L"示例应用B.exe");
    HWND wc = create_fake_popup(L"窗口 C", 460, 60, 4503, L"示例应用C.exe");
    g_list_windows[g_list_window_count++] = wa;
    g_list_windows[g_list_window_count++] = wb;
    g_list_windows[g_list_window_count++] = wc;

    struct fixture f;
    fixture_init(&f, root, L"matrix", NULL, false);
    HWND lilith = create_lilith_window(&f.ctx);
    CHECK(lilith != NULL, "matrix real main window created");
    f.ctx.window_hwnd = lilith;
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t status[1024], hint[512], btn[64], sum[256];
    int ra = find_row_by_hwnd(list, wa);
    int rb = find_row_by_hwnd(list, wb);
    int rc = find_row_by_hwnd(list, wc);
    CHECK(ra >= 0 && rb >= 0 && rc >= 0, "matrix rows map to A/B/C");

#define MATRIX_LOG(name) do { pump_dialog(f.panel, 30); log_matrix_step(name, &f, list, apply, wa, wb, wc); } while (0)
#define MATRIX_SELECT(win) do { int row__ = find_row_by_hwnd(list, (win)); select_row_and_notify(&f, list, row__); } while (0)
#define MATRIX_CLICK_APPLY() SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply)
#define MATRIX_TEXT() do { \
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024); \
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512); \
    get_item_text(f.panel, IDC_SUMMARY_HINT, sum, 256); \
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64); \
} while (0)

    // 1) Start A -> waiting -> success; cancel is allowed while pending.
    MATRIX_SELECT(wa);
    MATRIX_LOG("s1_select_a");
    CHECK(g_guard_arm_calls == 0 && g_guard_disarm_calls == 0,
          "matrix selection executes no operation");
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s1_a_pending");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == wa && g_guard_armed,
          "matrix apply A calls guard once");
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 && wcscmp(sum, L"请稍候") == 0 &&
          wcsstr(status, L"成功") == NULL,
          "matrix pending two-line copy is processing without success");
    CHECK(wcscmp(btn, L"取消保护") == 0 && wcsstr(g_tray_tip, L"正在应用保护") != NULL,
          "matrix pending button/tray agree with processing");
    // Cancel while pending: allowed and confirmed only after guard unarmed.
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s1_a_pending_cancel");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == 1 && !g_guard_armed, "matrix pending cancel disarms once");
    CHECK(wcscmp(hint, L"已停止") == 0 && wcsstr(sum, L"已应用") == NULL &&
          wcsstr(status, L"正在保护") == NULL,
          "matrix pending cancel shows stopped only");
    CHECK(wcscmp(btn, L"应用") == 0 && wcsstr(g_tray_tip, L"已停止") != NULL,
          "matrix pending cancel restores apply/tray stopped");
    // Start A again and confirm success.
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s1_a_restart_pending");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s1_a_success");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == 2 && wcscmp(hint, L"此窗口已应用") == 0 &&
          wcsstr(sum, L"共 1 个窗口，已应用 1 个") != NULL,
          "matrix confirmed success names selected window and roster count");
    CHECK(wcscmp(btn, L"取消保护") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1") == 0,
          "matrix confirmed success hint/button/tray agree");

    // 2) Start A -> asynchronous failure (guard accepted, worker reports fail).
    MATRIX_CLICK_APPLY(); // stop A
    MATRIX_LOG("s2_stop_a");
    MATRIX_CLICK_APPLY(); // start A pending
    int arms_before_async = g_guard_arm_calls;
    g_status_snapshot.active = 1; g_status_snapshot.ok = 0; g_status_snapshot.fail = 1;
    g_status_snapshot.degraded_err = 8;
    StringCchCopyW(g_status_snapshot.fail_img, ARRAYSIZE(g_status_snapshot.fail_img),
                   L"示例应用A.exe");
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s2_a_async_failure");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_async && g_guard_armed == true &&
          g_guard_target == wa,
          "matrix async failure keeps accepted guard target");
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL &&
          (wcsstr(status, L"错误码 8") != NULL || wcsstr(status, L"错误 8") != NULL) &&
          wcsstr(status, L"成功") == NULL && wcsstr(status, L"正在保护") == NULL,
          "matrix async failure reports failure in detail area without claiming protection");
    CHECK(wcsstr(sum, L"共 1 个窗口，失败 1 个") != NULL &&
          wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 失败 1，请重试") == 0,
          "matrix async failure summary/button/tray are actionable and consistent");
    // Retry A: explicit apply must re-arm rather than disarm the failed target.
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s2_a_retry_pending");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_async + 1 &&
          wcscmp(hint, L"正在应用，请稍候") == 0 && wcsstr(status, L"失败原因") == NULL,
          "matrix retry after async failure restarts processing");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s2_a_retry_success");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 && wcsstr(sum, L"已应用 1 个") != NULL,
          "matrix retry reaches confirmed success");

    // 3) A success -> select B -> B request fails -> reselect A / C / B.
    int arms_before_b = g_guard_arm_calls;
    int disarms_before_b = g_guard_disarm_calls;
    MATRIX_SELECT(wb);
    MATRIX_LOG("s3_select_b");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_b && g_guard_disarm_calls == disarms_before_b &&
          wcscmp(hint, L"此窗口尚未应用") == 0 &&
          wcsstr(sum, L"共 1 个窗口，已应用 1 个") != NULL,
          "matrix selecting B does not operate while roster keeps A applied");
    CHECK(wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1") == 0,
          "matrix selected B hint/button/tray stay neutral about B");
    g_reject_arm = true;
    MATRIX_CLICK_APPLY();
    g_reject_arm = false;
    MATRIX_LOG("s3_b_failed");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_b + 1 && g_guard_armed && g_guard_target == wa,
          "matrix failed B attempt keeps prior A target");
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL && wcsstr(status, L"无法保护所选窗口") != NULL,
          "matrix B failure detail is shown while A stays in roster summary");
    CHECK(wcsstr(sum, L"共 1 个窗口，已应用 1 个") != NULL &&
          wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，失败 1") == 0,
          "matrix B failure summary/button/tray match global counts");
    int arms_before_reselect = g_guard_arm_calls;
    int disarms_before_reselect = g_guard_disarm_calls;
    MATRIX_SELECT(wa);
    MATRIX_LOG("s3_reselect_a");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_reselect &&
          g_guard_disarm_calls == disarms_before_reselect,
          "matrix reselecting A executes no operation");
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 && wcsstr(sum, L"已应用 1 个") != NULL &&
          wcsstr(status, L"失败原因") == NULL,
          "matrix reselect A shows effective A and hides B failure detail");
    CHECK(wcscmp(btn, L"取消保护") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，失败 1") == 0,
          "matrix reselect A keeps global failure count in tray despite healthy selection");
    MATRIX_SELECT(wc);
    MATRIX_LOG("s3_reselect_c");
    MATRIX_TEXT();
    CHECK(g_guard_arm_calls == arms_before_reselect &&
          g_guard_disarm_calls == disarms_before_reselect,
          "matrix reselecting C executes no operation");
    CHECK(wcscmp(hint, L"此窗口尚未应用") == 0 && wcsstr(sum, L"已应用 1 个") != NULL &&
          wcsstr(status, L"失败原因") == NULL,
          "matrix reselect C shows A count without attaching B failure to C");
    CHECK(wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，失败 1") == 0,
          "matrix reselect C keeps global failure count without attaching it to C");
    MATRIX_SELECT(wb);
    MATRIX_LOG("s3_reselect_b");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL && wcscmp(btn, L"应用") == 0,
          "matrix reselect B still identifies B failure as current selected attempt");

    // 4a) Panel stop -> late notification -> reopen.
    MATRIX_SELECT(wa);
    int disarm_before_panel = g_guard_disarm_calls;
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s4a_panel_stop");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_panel + 1 && !g_guard_armed,
          "matrix panel stop executes once");
    CHECK(wcscmp(hint, L"已停止") == 0 && wcscmp(sum, L"点击“应用”保护此窗口") == 0 &&
          wcsstr(status, L"成功") == NULL && wcsstr(status, L"失败原因") == NULL &&
          wcscmp(btn, L"应用") == 0 && wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix panel stop clears old failure/success and shows stopped everywhere");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    PostMessageW(lilith, WM_JYB_STATUS, 0, 0);
    MATRIX_LOG("s4a_late_status");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"已停止") == 0 && wcsstr(sum, L"已应用") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix late status cannot revive old success or failure after stop");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
    activate_for_input(f.panel);
    pump_dialog(f.panel, 120);
    MATRIX_LOG("s4a_reopen");
    MATRIX_TEXT();
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 && wcscmp(sum, L"选择窗口后点击应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix reopen after stop keeps stopped tray and clears selection");

    // 4b) Tray stop via real message dispatch (ID_STOP_PROTECT) -> late/repeat -> reopen.
    MATRIX_SELECT(wa);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s4b_a_success");
    MATRIX_SELECT(wb);
    g_reject_arm = true;
    MATRIX_CLICK_APPLY();
    g_reject_arm = false;
    MATRIX_SELECT(wa);
    MATRIX_LOG("s4b_b_failed_then_a");
    int disarm_before_tray = g_guard_disarm_calls;
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    MATRIX_LOG("s4b_tray_stop");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_tray + 1 && !g_guard_armed,
          "matrix tray stop executes once");
    CHECK(wcscmp(hint, L"已停止") == 0 && wcsstr(sum, L"已应用") == NULL &&
          wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix tray stop clears old failure and shows stopped everywhere");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    PostMessageW(lilith, WM_JYB_STATUS, 0, 0);
    MATRIX_LOG("s4b_late_status");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"已停止") == 0 && wcsstr(sum, L"已应用") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix tray late status cannot revive old results");
    int disarm_before_repeat = g_guard_disarm_calls;
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    MATRIX_LOG("s4b_repeat_tray_stop");
    CHECK(g_guard_disarm_calls == disarm_before_repeat,
          "matrix repeated tray stop does not execute stop again");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
    activate_for_input(f.panel);
    pump_dialog(f.panel, 120);
    MATRIX_LOG("s4b_reopen");
    MATRIX_TEXT();
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix reopen after tray stop keeps stopped tray");

    // 4c) Stop unconfirmed and stop failure must never show stopped early.
    MATRIX_SELECT(wa);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s4c_a_success");
    g_disarm_unconfirmed = true;
    int disarm_before_unconfirmed = g_guard_disarm_calls;
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s4c_stop_unconfirmed");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_unconfirmed + 1 && g_guard_armed,
          "matrix unconfirmed stop called disarm once but guard still armed");
    CHECK(wcscmp(hint, L"正在停止，请稍候") == 0 &&
          wcsstr(sum, L"已应用 1 个") != NULL &&
          wcsstr(status, L"已停止") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 正在停止保护…") == 0 &&
          wcscmp(btn, L"取消保护") == 0,
          "matrix unconfirmed stop never claims stopped");
    g_disarm_unconfirmed = false;
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s4c_stop_unconfirmed_retry");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_unconfirmed + 2 && !g_guard_armed &&
          wcscmp(hint, L"已停止") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix confirmed retry reaches stopped");
    MATRIX_SELECT(wa);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s4c_a_success_again");
    g_disarm_fail = true;
    int disarm_before_fail = g_guard_disarm_calls;
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s4c_stop_failed");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_fail + 1 && g_guard_armed,
          "matrix failed stop keeps guard armed");
    CHECK(wcscmp(hint, L"停止失败，请重试停止") == 0 &&
          wcsstr(sum, L"已应用 1 个") != NULL &&
          wcsstr(status, L"停止失败原因") != NULL && wcsstr(status, L"已停止") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 停止失败，仍在保护，请重试停止") == 0 &&
          wcscmp(btn, L"取消保护") == 0,
          "matrix stop failure never claims stopped and keeps retry action");
    g_disarm_fail = false;
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s4c_stop_failed_retry");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_fail + 2 && !g_guard_armed &&
          wcscmp(hint, L"已停止") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix stop failure retry reaches stopped");
    // Tray entry also handles stop failure without premature stopped.
    MATRIX_SELECT(wa);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s4c_a_success_tray_fail");
    g_disarm_fail = true;
    int disarm_before_tray_fail = g_guard_disarm_calls;
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    MATRIX_LOG("s4c_tray_stop_failed");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_tray_fail + 1 && g_guard_armed &&
          wcscmp(hint, L"停止失败，请重试停止") == 0 &&
          wcsstr(status, L"停止失败原因") != NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 停止失败，仍在保护，请重试停止") == 0,
          "matrix tray stop failure never claims stopped");
    g_disarm_fail = false;
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    MATRIX_LOG("s4c_tray_stop_retry");
    MATRIX_TEXT();
    CHECK(g_guard_disarm_calls == disarm_before_tray_fail + 2 && !g_guard_armed &&
          wcscmp(hint, L"已停止") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix tray stop retry reaches stopped");

    // 5) A success -> current window closes -> clear selection -> refresh.
    MATRIX_SELECT(wa);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s5_a_success");
    int arms_before_close = g_guard_arm_calls;
    int disarm_before_close = g_guard_disarm_calls;
    DestroyWindow(wa);
    g_guard_armed = false; g_guard_target = NULL; g_guard_target_count = 0;
    f.ctx.guard.armed = false;
    ZeroMemory(&g_status_snapshot, sizeof(g_status_snapshot));
    g_status_target_hwnd = NULL;
    PostMessageW(lilith, WM_JYB_STATUS, 0, 0);
    MATRIX_LOG("s5_target_closed_status");
    MATRIX_TEXT();
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0 &&
          wcsstr(status, L"当前操作") == NULL,
          "matrix closed target tray agrees on stopped; detail has no operation summary");
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    MATRIX_LOG("s5_closed_selection");
    MATRIX_TEXT();
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(sum, L"所选窗口已关闭，请刷新列表") == 0 &&
          wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix closed target clears selection with matching two-line hint/button/tray");
    g_list_windows[0] = wb; g_list_windows[1] = wc; g_list_window_count = 2;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    MATRIX_LOG("s5_refresh");
    MATRIX_TEXT();
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 2 &&
          SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(sum, L"选择窗口后点击应用") == 0 &&
          g_guard_arm_calls == arms_before_close && g_guard_disarm_calls == disarm_before_close &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "matrix refresh after close does not auto-select or operate another window");

    // 6) A/B quick switch -> new operation starts -> old signal/result arrives.
    MATRIX_SELECT(wb);
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wb;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_b_success");
    PostMessageW(lilith, WM_JYB_STATUS, 0, 0); // queued refresh signal from old success
    MATRIX_SELECT(wc);
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s6_queued_signal_new_op");
    MATRIX_TEXT();
    CHECK(g_guard_target == wc && g_guard_armed &&
          wcscmp(hint, L"正在应用，请稍候") == 0 && wcsstr(status, L"成功") == NULL &&
          wcsstr(g_tray_tip, L"正在应用保护") != NULL,
          "matrix queued status refresh signal reads new C operation, not old B success");
    // Actual old B success result delivered while C is pending must not apply to C.
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wb;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_stale_old_success");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 && wcsstr(status, L"成功") == NULL,
          "matrix stale old success result cannot mark new C operation successful");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wc;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_new_c_success");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 && wcsstr(sum, L"已应用 1 个") != NULL,
          "matrix new C result becomes success only for C");
    // B was protected in parallel with C: selecting B shows cancel, removing B keeps C.
    MATRIX_SELECT(wb);
    MATRIX_TEXT();
    CHECK(guard_is_armed(&f.ctx) && guard_target_count(&f.ctx) == 2 &&
          guard_is_target_armed(&f.ctx, wb) && guard_is_target_armed(&f.ctx, wc) &&
          wcscmp(hint, L"此窗口已应用") == 0 && wcscmp(btn, L"取消保护") == 0,
          "matrix selecting B while B and C both protected shows cancel state");
    MATRIX_CLICK_APPLY();
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wc;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_b_cancelled_c_remains");
    MATRIX_TEXT();
    CHECK(guard_is_armed(&f.ctx) && guard_target_count(&f.ctx) == 1 &&
          !guard_is_target_armed(&f.ctx, wb) && guard_is_target_armed(&f.ctx, wc) &&
          wcscmp(hint, L"此窗口尚未应用") == 0 && wcscmp(btn, L"应用") == 0,
          "matrix removing B keeps C protected and B selection returns neutral");
    MATRIX_CLICK_APPLY();
    MATRIX_LOG("s6_b_new_pending");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 && wcsstr(status, L"失败原因") == NULL,
          "matrix new B operation starts processing");
    g_status_snapshot.active = 1; g_status_snapshot.ok = 0; g_status_snapshot.fail = 1;
    g_status_snapshot.pending = 0;
    g_status_snapshot.degraded_err = 7; g_status_snapshot.fail_img[0] = L'\0';
    g_status_target_hwnd = wc; // stale failure belongs to old C
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_stale_old_failure");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 && wcsstr(status, L"失败原因") == NULL,
          "matrix stale old failure result cannot mark new B operation failed");
    g_status_target_hwnd = wb;
    g_status_snapshot.active = 1; g_status_snapshot.ok = 0; g_status_snapshot.fail = 1;
    g_status_snapshot.pending = 0;
    g_status_snapshot.degraded_err = 7;
    notify_refresh_status(&f.ctx);
    MATRIX_LOG("s6_new_b_failure");
    MATRIX_TEXT();
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(status, L"失败原因") != NULL && wcsstr(status, L"错误码 7") != NULL &&
          wcsstr(status, L"成功") == NULL &&
          wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 失败 1，请重试") == 0,
          "matrix new B failure applies only to B with actionable hint");

#undef MATRIX_LOG
#undef MATRIX_SELECT
#undef MATRIX_CLICK_APPLY
#undef MATRIX_TEXT
    DestroyWindow(lilith);
    fixture_destroy(&f);
    destroy_list_windows();
}

// ---- sixth-round duplicate lifecycle test --------------------------------
static int dir_entry_count(const wchar_t* dir) {
    wchar_t pat[MAX_PATH];
    StringCchPrintfW(pat, MAX_PATH, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

static void test_round6_duplicate_lifecycle(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini = L"[Config]\r\nAutoStart=1\r\nScale=100\r\n[Extra]\r\nKeep=me\r\n";
    struct fixture f;
    fixture_init(&f, root, L"dup_lifecycle", base_ini, false);
    unsigned char* ini_before = NULL; DWORD ini_len = 0;
    CHECK(read_all(f.ini, &ini_before, &ini_len), "snapshot duplicate lifecycle INI");
    g_list_window_count = 0;
    fixture_show(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t text[512], hint[512], r6_empty_sum[256];
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, r6_empty_sum, 256);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0 && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"暂无可选窗口") == 0 &&
          wcscmp(r6_empty_sum, L"打开窗口后，请刷新列表") == 0,
          "round6 duplicate lifecycle starts from empty list");

    wchar_t long_cn[300];
    StringCchCopyW(long_cn, ARRAYSIZE(long_cn), L"SECRET_TITLE_MARKER_秘密标题：");
    for (int i = 0; i < 12; i++) StringCchCatW(long_cn, ARRAYSIZE(long_cn), L"中文测试");
    HWND a1 = create_fake_popup(L"同名窗口", 100, 120, 4911, L"示例应用A.exe");
    HWND a2 = create_fake_popup(L"同名窗口", 420, 120, 4911, L"示例应用A.exe");
    HWND b1 = create_fake_popup(L"跨应用同名", 100, 220, 4912, L"示例应用B.exe");
    HWND b2 = create_fake_popup(L"跨应用同名", 100, 220, 4913, L"示例应用C.exe");
    HWND c1 = create_fake_popup(L"完全重合", 300, 320, 4914, L"示例应用D.exe");
    HWND c2 = create_fake_popup(L"完全重合", 300, 320, 4914, L"示例应用D.exe");
    HWND d1 = create_fake_popup(long_cn, 500, 420, 4915, L"示例应用E.exe");
    HWND d2 = create_fake_popup(long_cn, 700, 420, 4915, L"示例应用E.exe");
    HWND all[] = { a1, a2, b1, b2, c1, c2, d1, d2 };
    for (int i = 0; i < 8; i++) g_list_windows[g_list_window_count++] = all[i];
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 8, "round6 duplicate lifecycle lists eight windows");
    wchar_t s1[1024], s2[1024], t1[1024], t2[1024];
    int ra1 = find_row_by_hwnd(list, a1), ra2 = find_row_by_hwnd(list, a2);
    int rb1 = find_row_by_hwnd(list, b1), rb2 = find_row_by_hwnd(list, b2);
    int rc1 = find_row_by_hwnd(list, c1), rc2 = find_row_by_hwnd(list, c2);
    int rd1 = find_row_by_hwnd(list, d1), rd2 = find_row_by_hwnd(list, d2);
    SendMessageW(list, LB_GETTEXT, ra1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, ra2, (LPARAM)s2);
    SendMessageW(list, LB_GETTEXT, rb1, (LPARAM)t1);
    SendMessageW(list, LB_GETTEXT, rb2, (LPARAM)t2);
    CHECK(wcscmp(s1, s2) != 0 && wcsstr(s1, L"示例应用A.exe") != NULL &&
          wcsstr(s1, L"位置 100,120") != NULL && wcsstr(s2, L"位置 420,120") != NULL,
          "round6 same-app duplicate labels readable by app and position");
    CHECK(wcsstr(t1, L"示例应用B.exe") != NULL && wcsstr(t2, L"示例应用C.exe") != NULL &&
          wcscmp(t1, t2) != 0, "round6 different-app duplicate labels readable by app");
    SendMessageW(list, LB_GETTEXT, rc1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, rc2, (LPARAM)s2);
    CHECK(wcsstr(s1, L"列表 #") != NULL && wcsstr(s2, L"列表 #") != NULL && wcscmp(s1, s2) != 0,
          "round6 same-position duplicates readable by list index");
    SendMessageW(list, LB_GETTEXT, rd1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, rd2, (LPARAM)s2);
    CHECK(wcsstr(s1, long_cn) != NULL && wcsstr(s2, long_cn) != NULL && wcscmp(s1, s2) != 0 &&
          wcsstr(s1, L"位置 500,420") != NULL && wcsstr(s2, L"位置 700,420") != NULL,
          "round6 long Chinese duplicate labels keep visible prefix and title");
    CHECK((HWND)SendMessageW(list, LB_GETITEMDATA, ra2, 0) == a2,
          "round6 duplicate row item data keeps exact HWND");

    select_row_and_notify(&f, list, ra2);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 1 && g_guard_last_armed == a2 && g_guard_last_armed != a1,
          "round6 selecting duplicate row targets exact second HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 1, "round6 duplicate cancel executes once");

    // Reorder and refresh: selection clears, labels follow HWND.
    g_list_windows[0] = a2; g_list_windows[1] = a1;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "round6 reorder refresh clears old selection");
    ra1 = find_row_by_hwnd(list, a1); ra2 = find_row_by_hwnd(list, a2);
    SendMessageW(list, LB_GETTEXT, ra1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, ra2, (LPARAM)s2);
    CHECK(wcsstr(s1, L"位置 100,120") != NULL && wcsstr(s2, L"位置 420,120") != NULL,
          "round6 reordered duplicate labels stay attached to HWND");

    // Close selected window: stale selection clears, apply disables, no callback.
    select_row_and_notify(&f, list, ra2);
    DestroyWindow(a2);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 40);
    wchar_t r6_sum[256];
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, r6_sum, 256);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          wcscmp(hint, L"尚未选择窗口") == 0 &&
          wcscmp(r6_sum, L"所选窗口已关闭，请刷新列表") == 0 &&
          g_guard_arm_calls == 1 && g_guard_disarm_calls == 1,
          "round6 closed selected duplicate clears selection with zero callbacks");

    // Close unselected window while another valid selection remains.
    select_row_and_notify(&f, list, rb2);
    DestroyWindow(b1);
    SendMessageW(f.panel, WM_JYB_PANEL_UPDATE, 0, 0);
    pump_dialog(f.panel, 30);
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == rb2 && IsWindowEnabled(apply) == TRUE,
          "round6 unselected close keeps valid selection");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 2 && g_guard_last_armed == b2,
          "round6 valid selection after unselected close targets its own HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 2, "round6 second cancel executes once");

    // Refresh removes closed windows; reopen a same-title window and refresh again.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 6 &&
          SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "round6 refresh removes closed windows without auto-select");
    HWND a3 = create_fake_popup(L"同名窗口", 420, 120, 4911, L"示例应用A.exe");
    g_list_windows[g_list_window_count++] = a3;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 7 &&
          SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE,
          "round6 reopened same-title window appears without auto-selection");
    int ra3 = find_row_by_hwnd(list, a3);
    ra1 = find_row_by_hwnd(list, a1);
    SendMessageW(list, LB_GETTEXT, ra1, (LPARAM)s1);
    SendMessageW(list, LB_GETTEXT, ra3, (LPARAM)s2);
    CHECK(ra3 >= 0 && wcscmp(s1, s2) != 0 && wcsstr(s2, L"位置 420,120") != NULL,
          "round6 reopened same-title window gets distinct readable label");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 2, "round6 direct apply with no selection triggers zero callbacks");
    select_row_and_notify(&f, list, ra3);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_arm_calls == 3 && g_guard_last_armed == a3,
          "round6 reopened same-title window operates by its new HWND");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    CHECK(g_guard_disarm_calls == 3, "round6 reopened window cancel executes once");

    CHECK(g_wp_calls == 0, "round6 duplicate lifecycle never writes configuration");
    CHECK(file_equals_raw(f.ini, ini_before, ini_len),
          "round6 duplicate lifecycle leaves INI byte-identical");
    CHECK(g_tel_event_calls == 0, "round6 duplicate lifecycle emits no local telemetry events");
    CHECK(dir_entry_count(f.dir) == 1, "round6 duplicate lifecycle leaves no extra local files");
    free(ini_before);
    fixture_destroy(&f);
    destroy_list_windows();
}

static void test_multi_window_roster(const wchar_t* root) {
    reset_counters();
    g_list_window_count = 0;
    HWND wa = create_fake_popup(L"并行窗口 A", 60, 60, 5101, L"示例应用A.exe");
    HWND wb = create_fake_popup(L"并行窗口 B", 260, 60, 5102, L"示例应用B.exe");
    g_list_windows[g_list_window_count++] = wa;
    g_list_windows[g_list_window_count++] = wb;

    struct fixture f;
    fixture_init(&f, root, L"multi_roster", NULL, false);
    HWND lilith = create_lilith_window(&f.ctx);
    CHECK(lilith != NULL, "multi roster real main window created");
    f.ctx.window_hwnd = lilith;
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t status[1024], hint[512], btn[64], multi_sum[256];
    int ra = find_row_by_hwnd(list, wa), rb = find_row_by_hwnd(list, wb);
    CHECK(ra >= 0 && rb >= 0, "multi roster rows map to A/B");

    // Add A, then add B without dropping A.
    select_row_and_notify(&f, list, ra);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    select_row_and_notify(&f, list, rb);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, multi_sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(wcscmp(hint, L"此窗口尚未应用") == 0 &&
          wcsstr(multi_sum, L"共 1 个窗口，已应用 1 个") != NULL &&
          wcscmp(btn, L"应用") == 0,
          "second window shows apply while first stays protected");
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    CHECK(g_guard_arm_calls == 2 && guard_target_count(&f.ctx) == 2 &&
          guard_is_target_armed(&f.ctx, wa) && guard_is_target_armed(&f.ctx, wb),
          "applying second window keeps both windows protected");
    g_status_snapshot.active = 2; g_status_snapshot.ok = 2; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wb;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, multi_sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已应用 2") == 0 &&
          wcsstr(status, L"当前操作") == NULL,
          "tray tip shows parallel global count; detail has no summary line");
    CHECK(wcscmp(hint, L"此窗口已应用") == 0 &&
          wcscmp(multi_sum, L"共 2 个窗口，已应用 2 个") == 0 &&
          wcscmp(btn, L"取消保护") == 0,
          "selected protected window first/second lines show total protected count");

    // Removing B keeps A protected.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_snapshot.pending = 0;
    g_status_target_hwnd = wa;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, multi_sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(guard_is_armed(&f.ctx) && guard_target_count(&f.ctx) == 1 &&
          !guard_is_target_armed(&f.ctx, wb) && guard_is_target_armed(&f.ctx, wa),
          "removing B keeps A protected");
    CHECK(wcscmp(hint, L"此窗口尚未应用") == 0 && wcscmp(btn, L"应用") == 0 &&
          wcsstr(multi_sum, L"共 1 个窗口，已应用 1 个") != NULL,
          "panel returns to apply state for removed B while A remains protected");

    // Re-add B and stop all via tray/menu ID_STOP_PROTECT.
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    pump_dialog(f.panel, 30);
    CHECK(guard_target_count(&f.ctx) == 2, "re-adding B restores two protected windows");
    g_status_snapshot.active = 2; g_status_snapshot.ok = 2; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wb;
    notify_refresh_status(&f.ctx);
    int disarm_before = g_guard_disarm_calls;
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    CHECK(g_guard_disarm_calls == disarm_before + 1 && !guard_is_armed(&f.ctx) &&
          guard_target_count(&f.ctx) == 0,
          "tray stop protection clears all roster windows");
    CHECK(wcscmp(hint, L"已停止") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "stopping all windows shows stopped first line and tray tip");

    DestroyWindow(lilith);
    fixture_destroy(&f);
    destroy_list_windows();
}

// ---- preferences modal dialog keyboard test ------------------------------
struct pref_find_ctx { HWND found; };

static BOOL CALLBACK prefs_find_cb(HWND hwnd, LPARAM lp) {
    struct pref_find_ctx* c = (struct pref_find_ctx*)lp;
    wchar_t cls[32] = { 0 };
    wchar_t title[64] = { 0 };
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetClassNameW(hwnd, cls, 32) <= 0 || wcscmp(cls, L"#32770") != 0) return TRUE;
    if (GetWindowTextW(hwnd, title, 64) <= 0 || wcscmp(title, L"偏好设置") != 0) return TRUE;
    c->found = hwnd;
    return FALSE;
}

struct pref_kb_state {
    int run;
    int phase;
    int guard;
    HWND dlg;
    int expected;
    int fwd[32];
    int nfwd;
    int rev[32];
    int nrev;
    int check_initial;
    int before_cmds;
    int initial_wait;
    bool shift_saved;
    BYTE saved_ks[256];
    int last_id;
    UINT pending_vk;
    bool pending_shift;
    int input_seq;
    int pending_input;
    int pending_replays;
    int replay_limit;
    int total_replays;
    int first_pass_inputs;
    int recovered_inputs;
    bool simulate_focus_loss;
    int focus_loss_stage;
    bool focus_loss_arm;
    bool focus_loss_done;
    bool focus_lost_sim;
    bool force_focus_loss_after_replay;
    bool expect_replay_limit;
    bool replay_limit_hit;
};
static struct pref_kb_state g_pkb;

static void prefs_log_step(const char* step) {
    HWND dlg = g_pkb.dlg;
    HWND f = GetFocus();
    int id = (f && dlg && IsChild(dlg, f)) ? GetDlgCtrlID(f) : 0;
    printf("INFO prefs_keyboard run=%d step=%s focus_id=%d visible=%d enabled=%d tabstop=%d\n",
           g_pkb.run, step, id,
           (f && IsWindowVisible(f)) ? 1 : 0,
           (f && IsWindowEnabled(f)) ? 1 : 0,
           (f && (GetWindowLongPtrW(f, GWL_STYLE) & WS_TABSTOP)) ? 1 : 0);
}

static void prefs_check_focus(const char* step) {
    prefs_log_step(step);
    HWND f = GetFocus();
    int id = focus_id_of(g_pkb.dlg);
    if (id != 0) g_pkb.last_id = id;
    CHECK(id != 0, "preferences focus stays on a dialog child");
    CHECK(f != NULL && IsWindowVisible(f) && IsWindowEnabled(f),
          "preferences focused control visible and enabled");
    CHECK(f != NULL && (GetWindowLongPtrW(f, GWL_STYLE) & WS_TABSTOP) != 0,
          "preferences focused control is a tabstop");
}

static void prefs_emit_key(UINT vk, bool shift) {
    HWND dlg = g_pkb.dlg;
    HWND target = GetFocus();
    if (!target || !IsChild(dlg, target)) target = dlg;
    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LPARAM down = 1 | ((LPARAM)scan << 16);
    LPARAM up = down | ((LPARAM)1 << 30) | ((LPARAM)1 << 31);
    if (shift) {
        GetKeyboardState(g_pkb.saved_ks);
        BYTE ks[256];
        memcpy(ks, g_pkb.saved_ks, sizeof(ks));
        ks[VK_SHIFT] = 0x80;
        ks[VK_LSHIFT] = 0x80;
        SetKeyboardState(ks);
        g_pkb.shift_saved = true;
    }
    PostMessageW(target, WM_KEYDOWN, vk, down);
    PostMessageW(target, WM_KEYUP, vk, up);
}

static void prefs_post_key(UINT vk, bool shift) {
    g_pkb.input_seq++;
    g_pkb.pending_input = g_pkb.input_seq;
    g_pkb.pending_vk = vk;
    g_pkb.pending_shift = shift;
    g_pkb.pending_replays = 0;
    printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=0 result=posted replays=0 reason=initial\n",
           g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)vk);
    if (g_pkb.simulate_focus_loss && g_pkb.focus_loss_arm && !g_pkb.focus_loss_done &&
        vk == VK_SPACE) {
        g_pkb.focus_loss_arm = false;
        g_pkb.focus_loss_done = true;
        g_pkb.focus_lost_sim = true;
        printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=0 result=focus_outside replays=0 reason=simulated_focus_loss\n",
               g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)vk);
        return;
    }
    prefs_emit_key(vk, shift);
}

static void prefs_restore_shift(void) {
    if (g_pkb.shift_saved) {
        SetKeyboardState(g_pkb.saved_ks);
        g_pkb.shift_saved = false;
    }
}

static void prefs_run1_tick(void) {
    HWND dlg = g_pkb.dlg;
    int id = focus_id_of(dlg);
    char step[48];
    switch (g_pkb.phase) {
    case 1:
        snprintf(step, sizeof(step), "tab_%d", g_pkb.nfwd);
        prefs_check_focus(step);
        if (id == IDC_AUTOSTART) {
            CHECK(g_pkb.nfwd == g_pkb.expected,
                  "preferences forward Tab visits every enabled tabstop once");
            CHECK(ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_AUTOSTART) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_DIAG_INTERVAL) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_DIAG_UPLOAD_NOW) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_BG_PATH) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_BG_CHOOSE) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_BG_PREVIEW) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDC_BG_SCALE) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDOK) &&
                  ids_contain(g_pkb.fwd, g_pkb.nfwd, IDCANCEL),
                  "preferences Tab reaches all template controls");
            g_pkb.rev[0] = IDC_AUTOSTART;
            g_pkb.nrev = 1;
            g_pkb.guard = 0;
            g_pkb.phase = 2;
            prefs_post_key(VK_TAB, true);
        }
        else if (id == 0 || g_pkb.nfwd >= 30 || ++g_pkb.guard > 30) {
            CHECK(false, "preferences forward Tab traversal returns to first control");
            g_pkb.run = 0;
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        }
        else {
            bool duplicate = false;
            for (int i = 0; i < g_pkb.nfwd; i++) if (g_pkb.fwd[i] == id) duplicate = true;
            CHECK(!duplicate, "preferences forward Tab does not revisit before full cycle");
            g_pkb.fwd[g_pkb.nfwd++] = id;
            prefs_post_key(VK_TAB, false);
        }
        break;
    case 2:
        prefs_check_focus("shift_tab_1");
        if (id == IDC_AUTOSTART || id == 0 || ++g_pkb.guard > 30) {
            CHECK(id != IDC_AUTOSTART, "preferences Shift+Tab from first control moves to last");
            g_pkb.run = 0;
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        }
        else {
            g_pkb.guard = 0;
            g_pkb.rev[g_pkb.nrev++] = id;
            g_pkb.phase = 3;
            prefs_post_key(VK_TAB, true);
        }
        break;
    case 3:
        snprintf(step, sizeof(step), "shift_tab_%d", g_pkb.nrev);
        prefs_check_focus(step);
        if (id == IDC_AUTOSTART) {
            CHECK(g_pkb.nrev == g_pkb.nfwd,
                  "preferences Shift+Tab cycle has same number of enabled tabstops");
            bool reverse_ok = (g_pkb.nrev == g_pkb.nfwd);
            if (reverse_ok) {
                for (int i = 0; i < g_pkb.nfwd; i++) {
                    if (g_pkb.rev[i] != g_pkb.fwd[(g_pkb.nfwd - i) % g_pkb.nfwd]) {
                        reverse_ok = false;
                        break;
                    }
                }
            }
            CHECK(reverse_ok, "preferences Shift+Tab visits same controls in reverse order");
            g_pkb.check_initial = IsDlgButtonChecked(dlg, IDC_AUTOSTART) == BST_CHECKED;
            g_pkb.phase = 4;
            prefs_post_key(VK_SPACE, false);
        }
        else if (id == 0 || g_pkb.nrev >= 30 || ++g_pkb.guard > 30) {
            CHECK(false, "preferences reverse Tab traversal returns to first control");
            g_pkb.run = 0;
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        }
        else {
            bool duplicate = false;
            for (int i = 0; i < g_pkb.nrev; i++) if (g_pkb.rev[i] == id) duplicate = true;
            CHECK(!duplicate, "preferences Shift+Tab does not revisit before full cycle");
            g_pkb.rev[g_pkb.nrev++] = id;
            prefs_post_key(VK_TAB, true);
        }
        break;
    case 4: {
        prefs_check_focus("space_autostart");
        int now = IsDlgButtonChecked(dlg, IDC_AUTOSTART) == BST_CHECKED;
        CHECK(now != g_pkb.check_initial, "Space toggles focused autostart checkbox");
        CHECK(g_wp_calls == 0 && g_autostart_calls == 0 &&
              g_diag_resched_calls == 0 && g_rebuild_calls == 0,
              "Space on checkbox does not save or apply preferences");
        g_pkb.phase = 5;
        g_pkb.guard = 0;
        prefs_post_key(VK_TAB, false);
        break;
    }
    case 5:
        snprintf(step, sizeof(step), "tab_to_upload_%d", g_pkb.guard + 1);
        prefs_check_focus(step);
        g_pkb.guard++;
        if (id == IDC_DIAG_UPLOAD_NOW) {
            g_pkb.before_cmds = g_main_cmd_count;
            g_pkb.phase = 6;
            if (g_pkb.simulate_focus_loss && g_pkb.focus_loss_stage == 1)
                g_pkb.focus_loss_arm = true;
            prefs_post_key(VK_SPACE, false);
        }
        else if (id == 0 || g_pkb.guard > 8) {
            CHECK(false, "preferences Tab reaches upload-now button");
            g_pkb.run = 0;
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        }
        else {
            prefs_post_key(VK_TAB, false);
        }
        break;
    case 6:
        prefs_check_focus("space_upload");
        CHECK(g_main_cmd_count == g_pkb.before_cmds + 1 &&
              g_main_cmds[g_pkb.before_cmds] == ID_DIAG_UPLOAD_NOW,
              "Space on upload-now forwards ID_DIAG_UPLOAD_NOW");
        CHECK(g_wp_calls == 0 && g_autostart_calls == 0 &&
              g_diag_resched_calls == 0 && g_rebuild_calls == 0 && g_msgbox_count == 0,
              "Space on upload-now causes no preference save side effects");
        g_pkb.phase = 7;
        prefs_post_key(VK_ESCAPE, false);
        break;
    case 7:
        CHECK(false, "Escape closes preferences modal loop before next timer tick");
        prefs_log_step("escape_timeout");
        g_pkb.run = 0;
        PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        break;
    }
}

static void prefs_run2_tick(void) {
    HWND dlg = g_pkb.dlg;
    int id = focus_id_of(dlg);
    char step[48];
    switch (g_pkb.phase) {
    case 21:
        snprintf(step, sizeof(step), "save_tab_%d", g_pkb.guard + 1);
        prefs_check_focus(step);
        if (id == IDOK) {
            g_pkb.phase = 22;
            if (g_pkb.simulate_focus_loss && g_pkb.focus_loss_stage == 2)
                g_pkb.focus_loss_arm = true;
            prefs_post_key(VK_SPACE, false);
        }
        else if (id == 0 || ++g_pkb.guard > 15) {
            CHECK(false, "preferences Tab reaches Save button");
            g_pkb.run = 0;
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        }
        else {
            prefs_post_key(VK_TAB, false);
        }
        break;
    case 22:
        prefs_log_step("save_timeout");
        CHECK(false, "Space on Save closes preferences modal loop");
        g_pkb.run = 0;
        PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        break;
    }
}

static void CALLBACK pref_kb_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD ticks) {
    (void)hwnd; (void)msg; (void)id; (void)ticks;
    if (g_pkb.run == 0) return;
    prefs_restore_shift();
    if (g_pkb.dlg == NULL) {
        struct pref_find_ctx fc = { 0 };
        EnumThreadWindows(GetCurrentThreadId(), prefs_find_cb, (LPARAM)&fc);
        if (fc.found == NULL) {
            if (++g_pkb.guard > 60) g_pkb.run = 0;
            return;
        }
        g_pkb.dlg = fc.found;
        g_pkb.guard = 0;
        g_pkb.last_id = IDC_AUTOSTART;
        if (focus_id_of(g_pkb.dlg) == 0 && g_pkb.initial_wait < 10) {
            // A background terminal or concurrent window can defer activation
            // of the modal dialog; retry activation only, never SetFocus a control.
            g_pkb.initial_wait++;
            SetActiveWindow(g_pkb.dlg);
            SetForegroundWindow(g_pkb.dlg);
            return;
        }
        if (g_pkb.run == 1) {
            prefs_check_focus("initial");
            CHECK(focus_id_of(g_pkb.dlg) == IDC_AUTOSTART,
                  "preferences default focus is first tabstop without manual SetFocus");
            g_pkb.expected = expected_tabstop_count(g_pkb.dlg);
            CHECK(g_pkb.expected >= 7, "preferences exposes enabled tabstops");
            g_pkb.fwd[0] = IDC_AUTOSTART;
            g_pkb.nfwd = 1;
            g_pkb.phase = 1;
            prefs_post_key(VK_TAB, false);
        }
        else {
            prefs_check_focus("save_initial");
            CHECK(focus_id_of(g_pkb.dlg) == IDC_AUTOSTART,
                  "preferences default focus is first tabstop in save run");
            g_pkb.phase = 21;
            prefs_post_key(VK_TAB, false);
        }
        return;
    }
    if (g_pkb.dlg != NULL && IsWindow(g_pkb.dlg)) {
        HWND focus = GetFocus();
        bool focus_on_child = focus != NULL && IsChild(g_pkb.dlg, focus) &&
                              !g_pkb.focus_lost_sim;
        if (g_pkb.pending_vk != 0 && focus_on_child) {
            int reps = g_pkb.pending_replays;
            if (reps == 0) {
                g_pkb.first_pass_inputs++;
                printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=0 result=delivered_first_pass replays=0 reason=first_attempt\n",
                       g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)g_pkb.pending_vk);
            }
            else {
                g_pkb.recovered_inputs++;
                printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=%d result=delivered_recovered replays=%d reason=focus_lost\n",
                       g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)g_pkb.pending_vk,
                       reps, reps);
            }
            g_pkb.pending_vk = 0;
            g_pkb.pending_shift = false;
        }
        else if (g_pkb.pending_vk != 0) {
            // A concurrently running test/desktop window can make the background
            // app lose activation between timer ticks. Restore the last confirmed
            // control and replay once per single input; never loop forever.
            if (g_pkb.pending_replays >= g_pkb.replay_limit) {
                printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=%d result=aborted replays=%d reason=replay_limit_exceeded\n",
                       g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)g_pkb.pending_vk,
                       g_pkb.pending_replays, g_pkb.pending_replays);
                g_pkb.replay_limit_hit = true;
                g_pkb.pending_vk = 0;
                if (!g_pkb.expect_replay_limit)
                    CHECK(false, "preferences key replay limited per single input");
                g_pkb.run = 0;
                PostMessageW(g_pkb.dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
                return;
            }
            g_pkb.pending_replays++;
            g_pkb.total_replays++;
            printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=%d result=replay replays=%d reason=focus_lost\n",
                   g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)g_pkb.pending_vk,
                   g_pkb.pending_replays, g_pkb.pending_replays);
            UINT vk = g_pkb.pending_vk;
            bool shift = g_pkb.pending_shift;
            if (GetActiveWindow() != g_pkb.dlg) SetActiveWindow(g_pkb.dlg);
            HWND c = GetDlgItem(g_pkb.dlg, g_pkb.last_id ? g_pkb.last_id : IDC_AUTOSTART);
            if (c != NULL && IsWindowVisible(c) && IsWindowEnabled(c)) {
                SetFocus(c);
                if (g_pkb.force_focus_loss_after_replay) {
                    g_pkb.force_focus_loss_after_replay = false;
                    g_pkb.focus_lost_sim = true;
                    printf("INFO prefs_keyboard run=%d input=%d phase=%d vk=%u attempt=%d result=focus_lost_again replays=%d reason=simulated_persistent_focus_loss\n",
                           g_pkb.run, g_pkb.pending_input, g_pkb.phase, (unsigned)vk,
                           g_pkb.pending_replays, g_pkb.pending_replays);
                    return;
                }
                g_pkb.focus_lost_sim = false;
                prefs_emit_key(vk, shift);
                return;
            }
        }
    }
    if (g_pkb.run == 1) prefs_run1_tick();
    else prefs_run2_tick();
}

static INT_PTR run_prefs_modal_keyboard_ex(struct fixture* f, int run, DWORD* elapsed,
                                           bool simulate_focus_loss, int focus_loss_stage,
                                           bool expect_replay_limit,
                                           bool force_focus_loss_after_replay) {
    ZeroMemory(&g_pkb, sizeof(g_pkb));
    g_pkb.run = run;
    g_pkb.phase = (run == 1) ? 0 : 20;
    g_pkb.replay_limit = 1;
    g_pkb.simulate_focus_loss = simulate_focus_loss;
    g_pkb.focus_loss_stage = focus_loss_stage;
    g_pkb.expect_replay_limit = expect_replay_limit;
    g_pkb.force_focus_loss_after_replay = force_focus_loss_after_replay;
    activate_for_input(f->main_wnd);
    pump_dialog(f->main_wnd, 60);
    UINT_PTR timer = SetTimer(NULL, 0, 80, pref_kb_timer);
    CHECK(timer != 0, "preferences keyboard timer started");
    DWORD start = GetTickCount();
    INT_PTR r = DialogBoxParamW(f->ctx.instance, MAKEINTRESOURCEW(IDD_PREFERENCES),
                                f->main_wnd, preferences, (LPARAM)&f->ctx);
    if (elapsed) *elapsed = GetTickCount() - start;
    KillTimer(NULL, timer);
    prefs_restore_shift();
    if (g_pkb.dlg != NULL)
        CHECK(!IsWindow(g_pkb.dlg), "preferences dialog destroyed when modal loop returns");
    g_pkb.run = 0;
    return r;
}

static INT_PTR run_prefs_modal_keyboard(struct fixture* f, int run, DWORD* elapsed) {
    return run_prefs_modal_keyboard_ex(f, run, elapsed, false, 0, false, false);
}

static void test_preferences_keyboard_message_loop(const wchar_t* root) {
    reset_counters();
    const wchar_t* base_ini =
        L"[Config]\r\nAutoStart=1\r\nScale=100\r\nBackground=C:\\old.png\r\n"
        L"[Telemetry]\r\nDiagIntervalMin=120\r\n";
    struct fixture f;
    fixture_init(&f, root, L"prefs_keys", base_ini, false);
    unsigned char* before = NULL; DWORD before_len = 0;
    CHECK(read_all(f.ini, &before, &before_len), "snapshot prefs keyboard INI");

    reset_counters();
    DWORD ms1 = 0;
    INT_PTR r1 = run_prefs_modal_keyboard(&f, 1, &ms1);
    int r1_replays = g_pkb.total_replays, r1_first = g_pkb.first_pass_inputs;
    int r1_recovered = g_pkb.recovered_inputs;
    printf("INFO prefs_keyboard run=1 result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
           (long)r1, (unsigned long)ms1, r1_replays, r1_first, r1_recovered);
    CHECK(r1 == IDCANCEL, "Escape ends preferences modal loop with IDCANCEL");
    CHECK(r1_replays == 0 && r1_recovered == 0 && r1_first > 0,
          "preferences cancel run has zero replays and records first-pass delivery");
    CHECK(g_main_cmd_count == 1 && g_main_cmds[0] == ID_DIAG_UPLOAD_NOW,
          "preferences keyboard upload-now forwarded once");
    CHECK(g_msgbox_count == 0 && g_wp_calls == 0 && g_rebuild_calls == 0 &&
          g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "preferences cancel run has zero save side effects");
    CHECK(f.ctx.autostart == 1 && f.ctx.diag_interval_min == 120 && f.ctx.scale_percent == 100,
          "preferences cancel run leaves context unchanged");
    CHECK(file_equals_raw(f.ini, before, before_len), "preferences cancel leaves INI byte-identical");

    reset_counters();
    DWORD ms2 = 0;
    INT_PTR r2 = run_prefs_modal_keyboard(&f, 2, &ms2);
    int r2_replays = g_pkb.total_replays, r2_first = g_pkb.first_pass_inputs;
    int r2_recovered = g_pkb.recovered_inputs;
    printf("INFO prefs_keyboard run=2 result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
           (long)r2, (unsigned long)ms2, r2_replays, r2_first, r2_recovered);
    CHECK(r2 == IDOK, "Space on Save ends preferences modal loop with IDOK");
    CHECK(r2_replays == 0 && r2_recovered == 0 && r2_first > 0,
          "preferences save run has zero replays and records first-pass delivery");
    CHECK(g_msgbox_count == 0 && g_rebuild_calls == 0 &&
          g_autostart_calls == 1 && g_diag_resched_calls == 1,
          "preferences keyboard save applies autostart/diag once without rebuild");
    CHECK(g_wp_calls > 0, "preferences keyboard save wrote INI");
    wchar_t got_diag[32] = { 0 }, got_scale[32] = { 0 };
    GetPrivateProfileStringW(L"Telemetry", L"DiagIntervalMin", L"", got_diag, 32, f.ini);
    GetPrivateProfileStringW(L"Config", L"Scale", L"", got_scale, 32, f.ini);
    CHECK(wcscmp(got_diag, L"120") == 0 && wcscmp(got_scale, L"100") == 0,
          "preferences keyboard save keeps saved values");

    // Five serial runs without replay: every input is delivered on first pass,
    // and Space/Save side effects still happen exactly once per run.
    for (int serial = 1; serial <= 5; serial++) {
        reset_counters();
        DWORD ms = 0;
        INT_PTR rc = run_prefs_modal_keyboard(&f, 1, &ms);
        int reps = g_pkb.total_replays, first = g_pkb.first_pass_inputs;
        int rec = g_pkb.recovered_inputs;
        CHECK(rc == IDCANCEL && reps == 0 && rec == 0 && first > 0,
              "serial preferences cancel run has no replay");
        CHECK(g_main_cmd_count == 1 && g_main_cmds[0] == ID_DIAG_UPLOAD_NOW &&
              g_msgbox_count == 0 && g_wp_calls == 0 && g_rebuild_calls == 0 &&
              g_autostart_calls == 0 && g_diag_resched_calls == 0,
              "serial preferences cancel run executes Space upload once with no save");
        printf("INFO prefs_keyboard serial=%d kind=cancel result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
               serial, (long)rc, (unsigned long)ms, reps, first, rec);

        reset_counters();
        INT_PTR rs = run_prefs_modal_keyboard(&f, 2, &ms);
        reps = g_pkb.total_replays; first = g_pkb.first_pass_inputs;
        rec = g_pkb.recovered_inputs;
        CHECK(rs == IDOK && reps == 0 && rec == 0 && first > 0,
              "serial preferences save run has no replay");
        CHECK(g_msgbox_count == 0 && g_rebuild_calls == 0 &&
              g_autostart_calls == 1 && g_diag_resched_calls == 1 && g_wp_calls > 0,
              "serial preferences save executes Space save once");
        printf("INFO prefs_keyboard serial=%d kind=save result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
               serial, (long)rs, (unsigned long)ms, reps, first, rec);
    }

    // Simulated focus loss: first attempt is recorded as focus_outside, then
    // one bounded replay delivers the same Space key without double execution.
    reset_counters();
    DWORD msf = 0;
    INT_PTR rf1 = run_prefs_modal_keyboard_ex(&f, 1, &msf, true, 1, false, false);
    int f1_replays = g_pkb.total_replays, f1_first = g_pkb.first_pass_inputs;
    int f1_recovered = g_pkb.recovered_inputs;
    CHECK(rf1 == IDCANCEL && f1_replays == 1 && f1_recovered >= 1 && f1_first > 0,
          "focus-loss upload run recovers with exactly one replay");
    CHECK(g_main_cmd_count == 1 && g_main_cmds[0] == ID_DIAG_UPLOAD_NOW &&
          g_msgbox_count == 0 && g_wp_calls == 0 && g_rebuild_calls == 0 &&
          g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "replayed Space upload executes once with no save side effects");
    printf("INFO prefs_keyboard focus_loss=upload result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
           (long)rf1, (unsigned long)msf, f1_replays, f1_first, f1_recovered);

    reset_counters();
    INT_PTR rf2 = run_prefs_modal_keyboard_ex(&f, 2, &msf, true, 2, false, false);
    int f2_replays = g_pkb.total_replays, f2_first = g_pkb.first_pass_inputs;
    int f2_recovered = g_pkb.recovered_inputs;
    CHECK(rf2 == IDOK && f2_replays == 1 && f2_first > 0,
          "focus-loss Save run recovers with exactly one replay");
    CHECK(g_msgbox_count == 0 && g_rebuild_calls == 0 &&
          g_autostart_calls == 1 && g_diag_resched_calls == 1 && g_wp_calls > 0,
          "replayed Space Save executes save exactly once");
    printf("INFO prefs_keyboard focus_loss=save result=%ld elapsed_ms=%lu replays=%d first_pass=%d recovered=%d\n",
           (long)rf2, (unsigned long)msf, f2_replays, f2_first, f2_recovered);

    // Persistent focus loss must hit the per-input replay limit and abort
    // without delivering the key or executing the action.
    reset_counters();
    INT_PTR rl = run_prefs_modal_keyboard_ex(&f, 1, &msf, true, 1, true, true);
    int l_replays = g_pkb.total_replays;
    CHECK(rl == IDCANCEL && g_pkb.replay_limit_hit && l_replays == 1 &&
          g_main_cmd_count == 0 && g_msgbox_count == 0 &&
          g_wp_calls == 0 && g_autostart_calls == 0 && g_diag_resched_calls == 0,
          "persistent focus loss hits per-input replay limit without duplicate key");
    printf("INFO prefs_keyboard replay_limit result=%ld replays=%d hit=%d main_cmds=%d\n",
           (long)rl, l_replays, g_pkb.replay_limit_hit ? 1 : 0, g_main_cmd_count);

    free(before);
    fixture_destroy(&f);
}

struct soak_resources {
    DWORD gdi;
    DWORD user;
    unsigned long long private_kb;
    unsigned long long working_kb;
};

enum soak_action_kind {
    SOAK_ACT_SHOW = 0,
    SOAK_ACT_REFRESH,
    SOAK_ACT_SELECT,
    SOAK_ACT_STATUS,
    SOAK_ACT_CLOSE,
    SOAK_ACT_CYCLE,
    SOAK_ACT_COUNT
};
static const char* const g_soak_action_names[SOAK_ACT_COUNT] = {
    "show", "refresh", "select", "status", "close", "cycle"
};
struct soak_action_stats {
    unsigned int* samples;
    size_t count;
    size_t cap;
    unsigned int max_us;
    unsigned long long slowest_iter;
    unsigned long long slowest_elapsed_s;
};
static LARGE_INTEGER g_soak_freq;

static void soak_sample(struct soak_resources* r) {
    ZeroMemory(r, sizeof(*r));
    r->gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    r->user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    PROCESS_MEMORY_COUNTERS_EX pmc;
    ZeroMemory(&pmc, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
        r->private_kb = (unsigned long long)pmc.PrivateUsage / 1024;
        r->working_kb = (unsigned long long)pmc.WorkingSetSize / 1024;
    }
}
static unsigned int soak_now_us(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (unsigned int)((c.QuadPart * 1000000ll) / g_soak_freq.QuadPart);
}
static void soak_record(struct soak_action_stats* s, unsigned int us,
                        unsigned long long iteration, unsigned long long elapsed_s,
                        bool keep) {
    if (!keep) return;
    if (us > s->max_us) {
        s->max_us = us;
        s->slowest_iter = iteration;
        s->slowest_elapsed_s = elapsed_s;
    }
    if (s->count == s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 4096;
        unsigned int* p = (unsigned int*)realloc(s->samples, ncap * sizeof(unsigned int));
        if (p == NULL) return;
        s->samples = p;
        s->cap = ncap;
    }
    s->samples[s->count++] = us;
}
static int soak_cmp_u32(const void* a, const void* b) {
    unsigned int x = *(const unsigned int*)a, y = *(const unsigned int*)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}
static void soak_print_action_stats(struct soak_action_stats* s, const char* name) {
    if (s->count == 0) return;
    unsigned int* tmp = (unsigned int*)malloc(s->count * sizeof(unsigned int));
    if (tmp == NULL) return;
    memcpy(tmp, s->samples, s->count * sizeof(unsigned int));
    qsort(tmp, s->count, sizeof(unsigned int), soak_cmp_u32);
    unsigned int med = tmp[s->count / 2];
    size_t p95_idx = (s->count * 95) / 100;
    if (p95_idx >= s->count) p95_idx = s->count - 1;
    unsigned int p95 = tmp[p95_idx];
    unsigned int mx = tmp[s->count - 1];
    printf("INFO soak action_stats action=%s count=%llu median_ms=%.3f p95_ms=%.3f max_ms=%.3f "
           "slowest_iter=%llu slowest_elapsed_s=%llu\n",
           name, (unsigned long long)s->count, med / 1000.0, p95 / 1000.0, mx / 1000.0,
           s->slowest_iter, s->slowest_elapsed_s);
    free(tmp);
}

static unsigned int soak_do_cycle(struct fixture* f, int iteration, bool close_after,
                                  bool keep_stats, unsigned long long elapsed_s,
                                  struct soak_action_stats stats[SOAK_ACT_COUNT],
                                  unsigned long long* actions_out, int* runtime_errors) {
    HWND list = GetDlgItem(f->panel, IDC_WINDOWS);
    unsigned int cycle_start = soak_now_us();
    unsigned int t0, us;
    if (!IsWindowVisible(f->panel)) {
        t0 = soak_now_us();
        ShowWindow(f->panel, SW_SHOW);
        us = soak_now_us() - t0;
        soak_record(&stats[SOAK_ACT_SHOW], us, iteration, elapsed_s, keep_stats);
        (*actions_out)++;
    }
    DWORD_PTR result = 0;
    t0 = soak_now_us();
    LRESULT sent = SendMessageTimeoutW(f->panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                                       (LPARAM)GetDlgItem(f->panel, IDC_REFRESH),
                                       SMTO_ABORTIFHUNG, 2000, &result);
    us = soak_now_us() - t0;
    soak_record(&stats[SOAK_ACT_REFRESH], us, iteration, elapsed_s, keep_stats);
    (*actions_out)++;
    if (sent == 0) (*runtime_errors)++;
    int count = (int)SendMessageW(list, LB_GETCOUNT, 0, 0);
    if (count != 4) (*runtime_errors)++;
    if (count > 0) {
        int row = iteration % count;
        t0 = soak_now_us();
        SendMessageW(list, LB_SETCURSEL, (WPARAM)row, 0);
        SendMessageW(f->panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
        us = soak_now_us() - t0;
        soak_record(&stats[SOAK_ACT_SELECT], us, iteration, elapsed_s, keep_stats);
        (*actions_out)++;
    }
    if ((iteration % 5) == 0) {
        t0 = soak_now_us();
        notify_refresh_status(&f->ctx);
        us = soak_now_us() - t0;
        soak_record(&stats[SOAK_ACT_STATUS], us, iteration, elapsed_s, keep_stats);
        (*actions_out)++;
    }
    if (close_after) {
        t0 = soak_now_us();
        SendMessageW(f->panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        us = soak_now_us() - t0;
        soak_record(&stats[SOAK_ACT_CLOSE], us, iteration, elapsed_s, keep_stats);
        (*actions_out)++;
    }
    pump_dialog(f->panel, 0);
    us = soak_now_us() - cycle_start;
    soak_record(&stats[SOAK_ACT_CYCLE], us, iteration, elapsed_s, keep_stats);
    return us;
}

static int run_soak(const wchar_t* root, int minutes) {
    reset_counters();
    QueryPerformanceFrequency(&g_soak_freq);
    create_list_windows();
    struct fixture f;
    fixture_init(&f, root, L"soak", NULL, false);
    fixture_show(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 4, "soak fixture has four fake windows");
    int soak_checks = 0, soak_failed = 0;
#define SOAK_CHECK(cond, msg) do { \
    soak_checks++; \
    if (!(cond)) { soak_failed++; printf("FAIL soak line %d: %s\n", __LINE__, msg); } \
} while (0)
    struct soak_action_stats stats[SOAK_ACT_COUNT];
    ZeroMemory(stats, sizeof(stats));
    unsigned long long actions = 0;
    int runtime_errors = 0;

    for (int i = 0; i < 20; i++)
        soak_do_cycle(&f, i, false, false, 0, stats, &actions, &runtime_errors);
    struct soak_resources base, after500, last;
    soak_sample(&base);
    printf("INFO soak baseline GDI=%lu USER=%lu private_kb=%llu working_kb=%llu\n",
           (unsigned long)base.gdi, (unsigned long)base.user, base.private_kb, base.working_kb);
    fflush(stdout);

    unsigned int max_cycle_us = 0;
    for (int i = 0; i < 500; i++) {
        unsigned int us = soak_do_cycle(&f, i, true, false, 0, stats, &actions, &runtime_errors);
        if (us > max_cycle_us) max_cycle_us = us;
        if ((i + 1) % 100 == 0) {
            struct soak_resources r;
            soak_sample(&r);
            printf("INFO soak open_refresh_close cycle=%d GDI=%lu USER=%lu private_kb=%llu "
                   "working_kb=%llu max_ms=%.3f\n",
                   i + 1, (unsigned long)r.gdi, (unsigned long)r.user, r.private_kb,
                   r.working_kb, max_cycle_us / 1000.0);
            fflush(stdout);
        }
    }
    soak_sample(&after500);
    printf("INFO soak after500 GDI=%lu USER=%lu private_kb=%llu working_kb=%llu max_ms=%.3f "
           "actions=%llu exceptions=%d\n",
           (unsigned long)after500.gdi, (unsigned long)after500.user, after500.private_kb,
           after500.working_kb, max_cycle_us / 1000.0, actions, runtime_errors);
    SOAK_CHECK(after500.gdi <= base.gdi + 8, "GDI objects stable after 500 open/refresh/close");
    SOAK_CHECK(after500.user <= base.user + 8, "USER objects stable after 500 open/refresh/close");
    SOAK_CHECK(max_cycle_us < 2000000, "500 open/refresh/close cycles remain responsive");
    fflush(stdout);

    ULONGLONG start = GetTickCount64();
    ULONGLONG deadline = (ULONGLONG)minutes * 60ull * 1000ull;
    ULONGLONG next_seg = 300ull * 1000ull;
    unsigned long long iterations = 0;
    unsigned int max_cycle = 0;
    last = after500;
    while (GetTickCount64() - start < deadline) {
        unsigned long long elapsed_s = (GetTickCount64() - start) / 1000;
        unsigned int us = soak_do_cycle(&f, (int)iterations, (iterations % 8) == 7, true,
                                        elapsed_s, stats, &actions, &runtime_errors);
        if (us > max_cycle) max_cycle = us;
        iterations++;
        ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= next_seg || elapsed >= deadline) {
            soak_sample(&last);
            int slow_idx = 0;
            for (int i = 1; i < SOAK_ACT_COUNT; i++)
                if (stats[i].max_us > stats[slow_idx].max_us) slow_idx = i;
            printf("INFO soak segment elapsed_s=%llu iterations=%llu actions=%llu GDI=%lu USER=%lu "
                   "private_kb=%llu working_kb=%llu exceptions=%d max_ms=%.3f slowest_action=%s "
                   "slowest_ms=%.3f slowest_iter=%llu\n",
                   elapsed / 1000, iterations, actions, (unsigned long)last.gdi,
                   (unsigned long)last.user, last.private_kb, last.working_kb,
                   runtime_errors + soak_failed, max_cycle / 1000.0,
                   g_soak_action_names[slow_idx], stats[slow_idx].max_us / 1000.0,
                   stats[slow_idx].slowest_iter);
            fflush(stdout);
            SOAK_CHECK(last.gdi <= base.gdi + 8, "GDI objects stable during interaction soak");
            SOAK_CHECK(last.user <= base.user + 8, "USER objects stable during interaction soak");
            SOAK_CHECK(last.private_kb <= after500.private_kb + 128 * 1024,
                       "private memory does not grow without bound during soak");
            SOAK_CHECK(max_cycle < 2000000, "interaction soak stays responsive");
            SOAK_CHECK(runtime_errors == 0, "no interaction runtime exceptions during soak");
            next_seg += 300ull * 1000ull;
        }
        Sleep(20);
    }
    soak_sample(&last);
    int slow_idx = 0;
    for (int i = 1; i < SOAK_ACT_COUNT; i++)
        if (stats[i].max_us > stats[slow_idx].max_us) slow_idx = i;
    printf("INFO soak final elapsed_s=%llu iterations=%llu actions=%llu GDI=%lu USER=%lu "
           "private_kb=%llu working_kb=%llu exceptions=%d max_ms=%.3f slowest_action=%s "
           "slowest_ms=%.3f slowest_iter=%llu slowest_elapsed_s=%llu\n",
           (GetTickCount64() - start) / 1000, iterations, actions, (unsigned long)last.gdi,
           (unsigned long)last.user, last.private_kb, last.working_kb,
           runtime_errors + soak_failed, max_cycle / 1000.0, g_soak_action_names[slow_idx],
           stats[slow_idx].max_us / 1000.0, stats[slow_idx].slowest_iter,
           stats[slow_idx].slowest_elapsed_s);
    for (int i = 0; i < SOAK_ACT_COUNT; i++)
        soak_print_action_stats(&stats[i], g_soak_action_names[i]);
    fflush(stdout);
    SOAK_CHECK(last.private_kb <= after500.private_kb + 128 * 1024,
               "final private memory remains bounded");
    SOAK_CHECK(max_cycle < 2000000, "no interaction hang up to final segment");
    SOAK_CHECK(runtime_errors == 0, "no interaction runtime exceptions up to final segment");
    for (int i = 0; i < SOAK_ACT_COUNT; i++) free(stats[i].samples);
    fixture_destroy(&f);
    destroy_list_windows();
#undef SOAK_CHECK
    printf("test_soak: %d checks, %d failed\n", soak_checks, soak_failed);
    return soak_failed == 0 ? 0 : 1;
}

static HDESK g_orig_desktop = NULL;
static HDESK g_iso_desktop = NULL;
static void enter_iso_desktop(void) {
    g_orig_desktop = GetThreadDesktop(GetCurrentThreadId());
    wchar_t name[64];
    StringCchPrintfW(name, ARRAYSIZE(name), L"JybTestDesktop_%lu_%lu",
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount64());
    g_iso_desktop = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (g_iso_desktop != NULL) {
        if (!SetThreadDesktop(g_iso_desktop)) {
            CloseDesktop(g_iso_desktop);
            g_iso_desktop = NULL;
        }
    }
    printf("INFO test_ui isolated_desktop=%d\n", g_iso_desktop != NULL ? 1 : 0);
}
static void leave_iso_desktop(void) {
    if (g_iso_desktop != NULL) {
        if (g_orig_desktop != NULL) SetThreadDesktop(g_orig_desktop);
        CloseDesktop(g_iso_desktop);
        g_iso_desktop = NULL;
    }
}

// ---- seventh-round: fullscreen scope text, display mode and mixed counts ----
static void test_scope_and_counts(const wchar_t* root) {
    reset_counters();
    g_list_window_count = 0;
    HWND wa = create_fake_popup(L"窗口 A", 60, 60, 5201, L"示例应用A.exe");
    HWND wb = create_fake_popup(L"窗口 B", 260, 60, 5202, L"示例应用B.exe");
    g_list_windows[g_list_window_count++] = wa;
    g_list_windows[g_list_window_count++] = wb;

    struct fixture f;
    fixture_init(&f, root, L"scope_counts", NULL, false);
    HWND lilith = create_lilith_window(&f.ctx);
    CHECK(lilith != NULL, "scope test main window created");
    f.ctx.window_hwnd = lilith;
    open_panel_keyboard(&f);
    HWND list = GetDlgItem(f.panel, IDC_WINDOWS);
    HWND apply = GetDlgItem(f.panel, IDC_APPLY_CHANGE);
    wchar_t status[1024], hint[512], btn[64], scope_sum[256];
    int ra = find_row_by_hwnd(list, wa);
    int rb = find_row_by_hwnd(list, wb);

    // A confirmed success + B pending: counts stay separate and never claim B success.
    g_per_target_status = true;
    select_row_and_notify(&f, list, ra);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wa;
    set_fake_target_status(wa, 1, 0, 0, 0);
    notify_refresh_status(&f.ctx);
    select_row_and_notify(&f, list, rb);
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
    g_status_snapshot.active = 2; g_status_snapshot.ok = 1; g_status_snapshot.pending = 1; g_status_snapshot.fail = 0;
    g_status_target_hwnd = wb;
    set_fake_target_status(wb, 0, 1, 0, 0);
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, scope_sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 &&
          wcsstr(scope_sum, L"已应用 1 个，处理中 1 个") != NULL &&
          wcsstr(status, L"当前操作") == NULL && wcsstr(status, L"已应用") == NULL,
          "A applied + B pending shows counts on second line, not detail area");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，处理中 1") == 0 &&
          wcscmp(btn, L"取消保护") == 0,
          "B pending tray/button/hint agree and do not claim protection");

    // B fails while A succeeded: counted separately, B still actionable.
    g_status_snapshot.active = 2; g_status_snapshot.ok = 1; g_status_snapshot.pending = 0; g_status_snapshot.fail = 1;
    g_status_snapshot.degraded_err = 8;
    StringCchCopyW(g_status_snapshot.fail_img, ARRAYSIZE(g_status_snapshot.fail_img), L"示例应用B.exe");
    g_status_target_hwnd = wb;
    set_fake_target_status(wb, 0, 0, 1, 8);
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, scope_sum, 256);
    get_item_text(f.panel, IDC_APPLY_CHANGE, btn, 64);
    CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
          wcsstr(scope_sum, L"已应用 1 个，失败 1 个") != NULL &&
          wcsstr(status, L"失败原因") != NULL &&
          (wcsstr(status, L"错误码 8") != NULL || wcsstr(status, L"错误 8") != NULL),
          "A applied + B failed shows counts on second line and reason in detail");
    CHECK(wcscmp(btn, L"应用") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已应用 1，失败 1") == 0,
          "B failure remains retryable and tray reports failure");

    // Unjoined fullscreen scope: visible in status/tray/hint; no auto selection or apply.
    int arms_before = g_guard_arm_calls;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    g_scope_snapshot.kind = GUARD_SCOPE_UNJOINED_FULLSCREEN;
    g_scope_snapshot.candidate_hwnd = wb;
    g_scope_snapshot.source_hwnd = wa;
    g_scope_snapshot.event_id = 1;
    SendMessageW(f.panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                 (LPARAM)GetDlgItem(f.panel, IDC_REFRESH));
    pump_dialog(f.panel, 30);
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, scope_sum, 256);
    CHECK(wcsstr(status, L"全屏窗口尚未加入") == NULL,
          "scope text is not duplicated in detail area");
    CHECK(wcscmp(hint, L"全屏窗口尚未加入保护") == 0 &&
          wcsstr(scope_sum, L"请刷新列表并手动加入") != NULL &&
          wcsstr(scope_sum, L"已应用 1 个，失败 1 个") != NULL,
          "first line shows unjoined scope; second line guides refresh with compact counts");
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 全屏窗口尚未加入；已应用 1，失败 1") == 0,
          "tray carries scope override plus global counts");
    CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR && IsWindowEnabled(apply) == FALSE &&
          g_guard_arm_calls == arms_before,
          "scope reminder never auto-selects or auto-applies");

    // Window mode is displayed separately from protection result.
    g_display_mode = GUARD_DISPLAY_FULLSCREEN;
    select_row_and_notify(&f, list, ra);
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    CHECK(wcsstr(status, L"窗口模式：全屏") != NULL, "fullscreen display mode shown in panel status");
    g_display_mode = GUARD_DISPLAY_UNKNOWN;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    CHECK(wcsstr(status, L"窗口模式：全屏待确认") != NULL, "unknown display mode shown as pending confirmation");
    g_display_mode = GUARD_DISPLAY_MAXIMIZED;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    CHECK(wcsstr(status, L"窗口模式：最大化") != NULL, "maximized display mode shown separately");
    g_display_mode = GUARD_DISPLAY_NORMAL;

    // Uncertain scope overrides tray and shows explicit unconfirmed text.
    g_scope_snapshot.kind = GUARD_SCOPE_UNCERTAIN;
    g_scope_snapshot.candidate_hwnd = wb;
    g_scope_snapshot.event_id = 2;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, scope_sum, 256);
    CHECK(wcscmp(hint, L"当前窗口状态待确认") == 0 &&
          wcsstr(scope_sum, L"请刷新列表并核对") != NULL &&
          wcsstr(status, L"全屏待确认") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 全屏待确认；已应用 1，失败 1") == 0,
          "uncertain scope tray override keeps global counts appended");

    // Original closed with remaining applied count.
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1; g_status_snapshot.fail = 0; g_status_snapshot.pending = 0;
    g_status_target_hwnd = wa;
    g_scope_snapshot.kind = GUARD_SCOPE_ORIGINAL_CLOSED;
    g_scope_snapshot.source_hwnd = wa;
    g_scope_snapshot.candidate_hwnd = NULL;
    g_scope_snapshot.event_id = 3;
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    get_item_text(f.panel, IDC_SUMMARY_HINT, scope_sum, 256);
    CHECK(wcscmp(hint, L"原窗口已关闭，请核对全屏") == 0 &&
          wcsstr(scope_sum, L"请刷新列表并核对全屏窗口") != NULL &&
          wcsstr(scope_sum, L"已应用 1 个") != NULL &&
          wcsstr(status, L"原窗口已关闭") == NULL &&
          wcscmp(g_tray_tip, L"JiYuBlind - 原窗口已关闭，请核对全屏窗口；已应用 1") == 0,
          "closed original shows scope line, guide+count second line and tray override with counts");

    // Resolve: scope disappears from panel/tray; old text cannot linger or revert success.
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    notify_refresh_status(&f.ctx);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    CHECK(wcsstr(status, L"全屏窗口尚未加入") == NULL && wcsstr(status, L"全屏待确认") == NULL &&
          wcsstr(status, L"原窗口已关闭") == NULL &&
          wcscmp(hint, L"此窗口已应用") == 0,
          "resolved scope leaves no stale reminder text and selected A shows applied");

    // Notify layer: first scope event shows; generic duplicate text within 60s is suppressed;
    // after resolving, a new event with the identical text must still pop once via force.
    {
        const wchar_t* scope_msg = L"全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。";
        int before = g_balloon_popup_count;
        notify_balloon_async(&f.ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_dialog(f.panel, 30);
        CHECK(g_balloon_popup_count == before + 1 && wcsstr(g_balloon_popup_text, L"全屏窗口尚未加入") != NULL,
              "first scope event pops one balloon");
        notify_balloon_async(&f.ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_dialog(f.panel, 30);
        CHECK(g_balloon_popup_count == before + 1,
              "generic same-text dedupe still suppresses non-event duplicate within 60s");
        notify_balloon_async_force(&f.ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_dialog(f.panel, 30);
        CHECK(g_balloon_popup_count == before + 2 && wcsstr(g_balloon_popup_text, L"全屏窗口尚未加入") != NULL,
              "new scope event after resolution bypasses same-text dedupe within 60s and pops once");
        notify_balloon_async(&f.ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_dialog(f.panel, 30);
        CHECK(g_balloon_popup_count == before + 2,
              "generic dedupe remains effective after a forced event");
    }

    // User stop clears scope and keeps stopped state.
    g_scope_snapshot.kind = GUARD_SCOPE_UNCERTAIN;
    g_scope_snapshot.event_id = 4;
    g_status_snapshot.active = 1; g_status_snapshot.ok = 1;
    notify_refresh_status(&f.ctx);
    SendMessageW(lilith, WM_COMMAND, MAKEWPARAM(ID_STOP_PROTECT, 0), 0);
    pump_dialog(f.panel, 30);
    get_item_text(f.panel, IDC_PROTECT_STATUS, status, 1024);
    get_item_text(f.panel, IDC_SCOPE_HINT, hint, 512);
    CHECK(g_scope_clear_calls > 0 && wcsstr(status, L"全屏待确认") == NULL &&
          wcscmp(hint, L"已停止") == 0 &&
          wcscmp(g_tray_tip, L"JiYuBlind - 已停止") == 0,
          "stop all clears scope reminder and shows stopped without resurrecting old text");

    DestroyWindow(lilith);
    fixture_destroy(&f);
    destroy_list_windows();
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    int soak_minutes = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--soak-minutes") == 0) soak_minutes = atoi(argv[i + 1]);
    }
    wchar_t root[MAX_PATH];
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(root, MAX_PATH, L"%sjyb_test_ui_%lu_%lu", tmp,
                     (unsigned long)GetCurrentThreadId(), (unsigned long)GetTickCount64());
    StringCchCopyW(g_root, MAX_PATH, root);
    make_dir(root);
    enter_iso_desktop();
    if (soak_minutes > 0) {
        int rc = run_soak(root, soak_minutes);
        leave_iso_desktop();
        remove_tree(root);
        return rc;
    }

    test_empty_and_list_behavior(root);
    test_title_order_close_edges(root);
    test_pause_notice_write_failure(root);
    test_preferences_validation_and_save(root);
    test_preferences_failure_edges(root);
    test_diag_update_commands(root);
    test_keyboard_message_loop(root);
    test_duplicate_window_identity(root);
    test_selection_staleness(root);
    test_operation_status_feedback(root);
    test_round5_state_matrix(root);
    test_multi_window_roster(root);
    test_round6_duplicate_lifecycle(root);
    test_preferences_keyboard_message_loop(root);
    test_scope_and_counts(root);
    test_gdi_user_stability(root);

    leave_iso_desktop();
    remove_tree(root);
    printf("test_ui: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
