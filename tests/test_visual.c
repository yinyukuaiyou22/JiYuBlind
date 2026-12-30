// Visual acceptance capture harness: real dialogs/resources with fake titles only.
// Writes 24-bit BMP screenshots to %JYB_SHOT_DIR% (default %TEMP%\jyb_shots).
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable:4273)

#include <windows.h>
DWORD WINAPI test_GetWindowThreadProcessId(HWND hwnd, LPDWORD pid);
HANDLE WINAPI test_OpenProcess(DWORD access, BOOL inherit, DWORD pid);
BOOL WINAPI test_QueryFullProcessImageNameW(HANDLE proc, DWORD flags, LPWSTR name, PDWORD size);
BOOL WINAPI test_CloseHandle(HANDLE h);
#define GetWindowThreadProcessId test_GetWindowThreadProcessId
#define OpenProcess test_OpenProcess
#define QueryFullProcessImageNameW test_QueryFullProcessImageNameW
#define CloseHandle test_CloseHandle

#include "lilith_is_all_you_need.h"
DWORD WINAPI test_GetCurrentProcessId(void);
BOOL CALLBACK test_EnumWindows(WNDENUMPROC, LPARAM);
DWORD WINAPI test_GetModuleFileNameW(HMODULE, LPWSTR, DWORD);
#define GetCurrentProcessId test_GetCurrentProcessId
#define EnumWindows test_EnumWindows
#include "control_panel.c"
#undef GetCurrentProcessId
#undef EnumWindows
#define GetModuleFileNameW test_GetModuleFileNameW
#include "config.c"
#undef GetModuleFileNameW
#include "notify.c"
#undef GetWindowThreadProcessId
#undef OpenProcess
#undef QueryFullProcessImageNameW
#undef CloseHandle

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t g_exe_dir[MAX_PATH];
static wchar_t g_shot_dir[MAX_PATH];
static HWND g_list_windows[32];
static int g_list_window_count = 0;
static int g_msgbox_count = 0;
static wchar_t g_msgbox_text[256];

struct fake_app_entry {
    HWND hwnd;
    DWORD pid;
    wchar_t exe[128];
};
static struct fake_app_entry g_fake_apps[64];
static int g_fake_app_count = 0;

static void clear_fake_apps(void) { g_fake_app_count = 0; }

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

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } } while (0)

DWORD WINAPI test_GetCurrentProcessId(void) { return 0x7FFFFFFF; }
DWORD WINAPI test_GetModuleFileNameW(HMODULE mod, LPWSTR buf, DWORD size) {
    (void)mod;
    StringCchPrintfW(buf, size, L"%s\\JiYuBlind.exe", g_exe_dir);
    return (DWORD)wcslen(buf);
}
BOOL CALLBACK test_EnumWindows(WNDENUMPROC proc, LPARAM lparam) {
    for (int i = 0; i < g_list_window_count; i++) {
        if (!proc(g_list_windows[i], lparam)) return FALSE;
    }
    return TRUE;
}

bool rebuild_background(struct context* ctx) { (void)ctx; return true; }
void show_preview_window(const wchar_t* path, int scale) { (void)path; (void)scale; }
bool safety_autostart_apply(struct context* ctx, bool enable) { (void)ctx; (void)enable; return true; }
void diag_reschedule(struct context* ctx) { (void)ctx; }
void diag_init(struct context* ctx) { (void)ctx; }
void diag_shutdown(struct context* ctx) { (void)ctx; }
void diag_trigger_now(struct context* ctx) { (void)ctx; }
static bool g_vis_armed = false;
static HWND g_vis_target = NULL;
static bool g_vis_reject_arm = false;
static struct guard_status_snapshot g_vis_status;
bool guard_is_armed(struct context* ctx) { (void)ctx; return g_vis_armed && g_vis_target != NULL; }
int guard_target_count(struct context* ctx) { (void)ctx; return g_vis_armed && g_vis_target != NULL ? 1 : 0; }
bool guard_is_target_armed(struct context* ctx, HWND hwnd) {
    (void)ctx;
    return g_vis_armed && g_vis_target != NULL && hwnd == g_vis_target;
}
HWND guard_target_hwnd(struct context* ctx) { (void)ctx; return g_vis_target; }
int guard_count(struct context* ctx) { (void)ctx; return g_vis_armed && g_vis_target ? 1 : 0; }
HWND guard_hwnd_at(struct context* ctx, int index) {
    (void)ctx;
    return (index == 0 && g_vis_armed) ? g_vis_target : NULL;
}
bool guard_arm_window(struct context* ctx, HWND hwnd) {
    (void)ctx;
    if (g_vis_reject_arm || hwnd == NULL) return false;
    g_vis_armed = true;
    g_vis_target = hwnd;
    ZeroMemory(&g_vis_status, sizeof(g_vis_status));
    g_vis_status.active = 1;
    return true;
}
bool guard_disarm_window(struct context* ctx, HWND hwnd) {
    (void)ctx; (void)hwnd;
    g_vis_armed = false;
    g_vis_target = NULL;
    ZeroMemory(&g_vis_status, sizeof(g_vis_status));
    return true;
}
bool guard_disarm_all(struct context* ctx) {
    (void)ctx;
    g_vis_armed = false;
    g_vis_target = NULL;
    ZeroMemory(&g_vis_status, sizeof(g_vis_status));
    return true;
}
void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (out) *out = g_vis_status;
}
void guard_get_target_status(struct context* ctx, HWND hwnd, struct guard_status_snapshot* out) {
    (void)ctx;
    if (!out) return;
    if (g_vis_armed && hwnd != NULL && hwnd == g_vis_target) *out = g_vis_status;
    else ZeroMemory(out, sizeof(*out));
}
static struct guard_scope_snapshot g_vis_scope;
void guard_get_scope_status(struct context* ctx, struct guard_scope_snapshot* out) {
    (void)ctx;
    if (out) *out = g_vis_scope;
}
void guard_scope_clear(struct context* ctx) {
    (void)ctx;
    ZeroMemory(&g_vis_scope, sizeof(g_vis_scope));
}
int guard_window_display_mode(HWND hwnd) { (void)hwnd; return GUARD_DISPLAY_NORMAL; }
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

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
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

static void pump_ms(int ms) {
    DWORD end = GetTickCount() + (DWORD)ms;
    MSG m;
    while (GetTickCount() < end) {
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
}

static void create_fake_windows(void) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    g_list_window_count = 0;
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"示例文档 - 记事本",
        WS_POPUP | WS_VISIBLE, 20, 20, 60, 30, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"示例浏览器 - 新标签页",
        WS_POPUP | WS_VISIBLE, 20, 20, 60, 30, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"示例聊天窗口（测试）",
        WS_POPUP | WS_VISIBLE, 20, 20, 60, 30, NULL, NULL, inst, NULL);
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", L"示例文档 - 记事本",
        WS_POPUP | WS_VISIBLE, 20, 20, 60, 30, NULL, NULL, inst, NULL);
    wchar_t longt[520];
    StringCchCopyW(longt, 520, L"超长标题测试：");
    for (int i = 0; i < 400; i++) {
        size_t n = wcslen(longt);
        if (n + 2 >= 520) break;
        longt[n] = L'长'; longt[n + 1] = 0;
    }
    g_list_windows[g_list_window_count++] = CreateWindowExW(0, L"STATIC", longt,
        WS_POPUP | WS_VISIBLE, 20, 20, 60, 30, NULL, NULL, inst, NULL);
}

static void destroy_fake_windows(void) {
    for (int i = 0; i < g_list_window_count; i++) {
        if (g_list_windows[i]) DestroyWindow(g_list_windows[i]);
    }
    g_list_window_count = 0;
    clear_fake_apps();
}

static HWND r4_popup(const wchar_t* title, int x, int y, DWORD pid, const wchar_t* exe) {
    HWND h = CreateWindowExW(0, L"STATIC", title, WS_POPUP | WS_VISIBLE,
                             x, y, 80, 30, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (h != NULL) set_fake_app(h, pid, exe);
    return h;
}

static void create_r4_windows(int scenario, wchar_t* long_out) {
    g_list_window_count = 0;
    clear_fake_apps();
    if (scenario == 0 || scenario == 3) {
        g_list_windows[g_list_window_count++] =
            r4_popup(L"同名窗口", 100, 120, 4601, L"示例应用A.exe");
        g_list_windows[g_list_window_count++] =
            r4_popup(L"同名窗口", 420, 120, 4601, L"示例应用A.exe");
    }
    else if (scenario == 1) {
        g_list_windows[g_list_window_count++] =
            r4_popup(L"跨应用同名", 100, 120, 4601, L"示例应用A.exe");
        g_list_windows[g_list_window_count++] =
            r4_popup(L"跨应用同名", 100, 120, 4602, L"示例应用B.exe");
    }
    else {
        StringCchCopyW(long_out, 300, L"超长中文重复标题：");
        for (int i = 0; i < 14; i++) StringCchCatW(long_out, 300, L"中文测试");
        g_list_windows[g_list_window_count++] =
            r4_popup(long_out, 100, 120, 4603, L"示例应用C.exe");
        g_list_windows[g_list_window_count++] =
            r4_popup(long_out, 420, 120, 4603, L"示例应用C.exe");
    }
}

static bool save_bits_bmp(const wchar_t* path, const void* bits, int w, int h) {
    int row = ((w * 3 + 3) / 4) * 4;
    DWORD imgsize = (DWORD)(row * h);
    BITMAPFILEHEADER bfh;
    ZeroMemory(&bfh, sizeof(bfh));
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(bfh) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + imgsize;
    BITMAPINFOHEADER bih;
    ZeroMemory(&bih, sizeof(bih));
    bih.biSize = sizeof(bih);
    bih.biWidth = w;
    bih.biHeight = h; // bottom-up file
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = imgsize;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bool ok = false;
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(f, &bfh, sizeof(bfh), &wr, NULL);
        WriteFile(f, &bih, sizeof(bih), &wr, NULL);
        const unsigned char* srcbits = (const unsigned char*)bits;
        unsigned char* line = (unsigned char*)malloc(row);
        if (line) {
            for (int r = h - 1; r >= 0; r--) {
                memset(line, 0, row);
                for (int c = 0; c < w; c++) {
                    const unsigned char* p = srcbits + (r * w + c) * 4;
                    line[c * 3 + 0] = p[0];
                    line[c * 3 + 1] = p[1];
                    line[c * 3 + 2] = p[2];
                }
                WriteFile(f, line, row, &wr, NULL);
            }
            free(line);
            ok = true;
        }
        CloseHandle(f);
    }
    return ok;
}

static bool capture_window(HWND hwnd, const wchar_t* name) {
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    RECT r;
    GetWindowRect(hwnd, &r);
    int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = NULL;
    HBITMAP bmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) return false;
    HDC mem = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(mem, bmp);
    // PrintWindow only renders the target window into our own DIB; it never
    // captures other desktop windows (no real chat/file content in evidence).
    BOOL ok = PrintWindow(hwnd, mem, 2 /* PW_RENDERFULLCONTENT */);
    if (!ok) ok = PrintWindow(hwnd, mem, 0);
    SelectObject(mem, old);
    DeleteDC(mem);
    wchar_t path[MAX_PATH];
    StringCchPrintfW(path, MAX_PATH, L"%s\\%s.bmp", g_shot_dir, name);
    bool saved = save_bits_bmp(path, bits, w, h);
    DeleteObject(bmp);
    printf("capture %ls: %dx%d printwindow=%d saved=%d\n", name, w, h, ok ? 1 : 0, saved ? 1 : 0);
    return saved && ok;
}

static void write_fixture(const wchar_t* name, const wchar_t* ini_text, wchar_t* ini_out) {
    StringCchPrintfW(g_exe_dir, MAX_PATH, L"%s\\%s", g_shot_dir, name);
    make_dir(g_exe_dir);
    StringCchPrintfW(ini_out, MAX_PATH, L"%s\\JiYuBlind.ini", g_exe_dir);
    DeleteFileW(ini_out);
    if (ini_text) write_utf16_file(ini_out, ini_text);
}

static void check_panel_geometry(HWND dlg, const char* label) {
    RECT cr;
    GetClientRect(dlg, &cr);
    int ids[] = { IDC_TITLE, IDC_REFRESH, IDC_SCOPE_HINT, IDC_MIGRATION, IDC_WINDOWS,
                  IDC_PROTECT_STATUS, IDC_SETTINGS, IDC_CHECK_UPDATE, IDC_APPLY_CHANGE };
    RECT rs[9];
    for (int i = 0; i < 9; i++) {
        HWND c = GetDlgItem(dlg, ids[i]);
        CHECK(c != NULL, "control exists");
        GetWindowRect(c, &rs[i]);
        MapWindowPoints(NULL, dlg, (POINT*)&rs[i], 2);
        CHECK(rs[i].left >= 0 && rs[i].top >= 0 && rs[i].right <= cr.right && rs[i].bottom <= cr.bottom,
              label);
    }
    // list must not overlap the hint/status/footer rows
    CHECK(rs[4].bottom <= rs[2].top, "list box ends above scope hint");
    CHECK(rs[2].bottom <= rs[3].top, "scope hint above migration line");
    CHECK(rs[3].bottom <= rs[5].top, "migration line above status box");
    CHECK(rs[5].bottom <= rs[6].top, "status box above bottom buttons");
    CHECK(rs[8].right <= cr.right && rs[8].bottom <= cr.bottom,
          "bottom apply button inside client");
    printf("INFO %s client=%ldx%ld list=%ldx%ld buttons_y=%ld\n", label,
           cr.right, cr.bottom, rs[4].right - rs[4].left, rs[4].bottom - rs[4].top, rs[6].top);
}

struct child_check_ctx {
    HWND dlg;
    const char* label;
    int count;
};

static BOOL CALLBACK check_child_cb(HWND child, LPARAM lp) {
    struct child_check_ctx* c = (struct child_check_ctx*)lp;
    if (!IsWindowVisible(child)) return TRUE;
    RECT r, cr;
    GetWindowRect(child, &r);
    MapWindowPoints(NULL, c->dlg, (POINT*)&r, 2);
    GetClientRect(c->dlg, &cr);
    c->count++;
    bool within = r.left >= 0 && r.top >= 0 && r.right <= cr.right && r.bottom <= cr.bottom;
    wchar_t cls[32] = { 0 };
    GetClassNameW(child, cls, ARRAYSIZE(cls));
    bool is_button = _wcsicmp(cls, L"Button") == 0;
    bool is_static = _wcsicmp(cls, L"Static") == 0;
    bool is_edit = _wcsicmp(cls, L"Edit") == 0;
    DWORD style = (DWORD)GetWindowLongPtrW(child, GWL_STYLE);
    bool multiline = is_edit && (style & ES_MULTILINE) != 0;
    wchar_t text[1024] = { 0 };
    GetWindowTextW(child, text, ARRAYSIZE(text));
    int text_ok = 1;
    int tw = 0, th = 0, cw = r.right - r.left, ch = r.bottom - r.top;
    if ((is_button || is_static || multiline) && text[0]) {
        HDC dc = GetDC(child);
        HFONT f = (HFONT)SendMessageW(child, WM_GETFONT, 0, 0);
        if (f == NULL) f = (HFONT)SendMessageW(c->dlg, WM_GETFONT, 0, 0);
        HGDIOBJ old = f ? SelectObject(dc, f) : NULL;
        RECT tr = { 0, 0, 0, 0 };
        if (multiline) {
            tr.right = cw;
            DrawTextW(dc, text, -1, &tr,
                      DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        }
        else {
            DrawTextW(dc, text, -1, &tr, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        }
        tw = tr.right - tr.left;
        th = tr.bottom - tr.top;
        if (old) SelectObject(dc, old);
        ReleaseDC(child, dc);
        text_ok = multiline ? (tw <= cw - 4 && th <= ch - 2)
                            : (tw <= cw - 4 && th <= ch - 2);
    }
    printf("INFO %s child id=%d class=%ls rect=%ld,%ld,%ld,%ld textw=%d texth=%d textfit=%d\n",
           c->label, GetDlgCtrlID(child), cls, r.left, r.top, r.right, r.bottom,
           tw, th, text_ok);
    CHECK(within, "child control inside dialog client");
    CHECK(text_ok, "child text not clipped");
    return TRUE;
}

static int check_dialog_children(HWND dlg, const char* label) {
    RECT cr;
    GetClientRect(dlg, &cr);
    printf("INFO %s client=%ldx%ld\n", label, cr.right, cr.bottom);
    struct child_check_ctx c;
    c.dlg = dlg;
    c.label = label;
    c.count = 0;
    EnumChildWindows(dlg, check_child_cb, (LPARAM)&c);
    CHECK(c.count >= 8, "dialog child controls present");
    return c.count;
}

typedef UINT(WINAPI* GetSysDpiFn)(void);
typedef UINT(WINAPI* GetWinDpiFn)(HWND);

static UINT query_sys_dpi(void) {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    GetSysDpiFn fn = u ? (GetSysDpiFn)(void*)GetProcAddress(u, "GetDpiForSystem") : NULL;
    return fn ? fn() : 0;
}

static UINT query_win_dpi(HWND hwnd) {
    if (!hwnd) return 0;
    HMODULE u = GetModuleHandleW(L"user32.dll");
    GetWinDpiFn fn = u ? (GetWinDpiFn)(void*)GetProcAddress(u, "GetDpiForWindow") : NULL;
    return fn ? fn(hwnd) : 0;
}

static void print_env_info(const char* tag, HWND hwnd) {
    struct {
        ULONG size, major, minor, build, platform;
        WCHAR csd[128];
    } vi;
    ZeroMemory(&vi, sizeof(vi));
    vi.size = sizeof(vi);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    typedef LONG(WINAPI* RtlGetVerFn)(void*);
    RtlGetVerFn rtl = nt ? (RtlGetVerFn)(void*)GetProcAddress(nt, "RtlGetVersion") : NULL;
    if (rtl) rtl(&vi);
    RECT work = { 0, 0, 0, 0 };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    printf("INFO env tag=%s os=%lu.%lu.%lu dpi_system=%u dpi_window=%u workarea=%ld,%ld,%ldx%ld\n",
           tag, (unsigned long)vi.major, (unsigned long)vi.minor, (unsigned long)vi.build,
           (unsigned)query_sys_dpi(), (unsigned)query_win_dpi(hwnd),
           work.left, work.top, work.right - work.left, work.bottom - work.top);
}

static DWORD WINAPI msgbox_thread(LPVOID p) {
    (void)p;
    MessageBoxW(NULL, L"缩放比例应为 5% 至 1000%。", L"背景", MB_ICONWARNING);
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    if (GetEnvironmentVariableW(L"JYB_SHOT_DIR", g_shot_dir, MAX_PATH) == 0) {
        GetTempPathW(MAX_PATH, g_shot_dir);
        StringCchCatW(g_shot_dir, MAX_PATH, L"jyb_shots");
    }
    make_dir(g_shot_dir);
    typedef BOOL(WINAPI* SetDpiCtxFn)(void*);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    SetDpiCtxFn set_dpi = (SetDpiCtxFn)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (set_dpi) set_dpi((void*)-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    print_env_info("start", NULL);

    HINSTANCE inst = GetModuleHandleW(NULL);
    struct context ctx;
    wchar_t ini[MAX_PATH];

    // 1) Empty list.
    write_fixture(L"empty", NULL, ini);
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.instance = inst;
    config_load(&ctx);
    notify_init(&ctx);
    g_list_window_count = 0;
    HWND panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL, dlg_proc, (LPARAM)&ctx);
    ctx.panel_ctx.panel_hwnd = panel;
    ShowWindow(panel, SW_SHOW);
    SetForegroundWindow(panel);
    pump_ms(450);
    print_env_info("panel_empty", panel);
    check_panel_geometry(panel, "panel_empty");
    check_dialog_children(panel, "panel_empty");
    CHECK(capture_window(panel, L"panel_empty"), "capture panel_empty");
    DestroyWindow(panel);
    pump_ms(250);

    // 2) Selected list with duplicate/long fake titles + focus ring on Refresh.
    write_fixture(L"selected", NULL, ini);
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.instance = inst;
    config_load(&ctx);
    notify_init(&ctx);
    create_fake_windows();
    panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL, dlg_proc, (LPARAM)&ctx);
    ctx.panel_ctx.panel_hwnd = panel;
    ShowWindow(panel, SW_SHOW);
    SetForegroundWindow(panel);
    pump_ms(350);
    HWND list = GetDlgItem(panel, IDC_WINDOWS);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 5, "five fake windows listed");
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
    HWND refresh = GetDlgItem(panel, IDC_REFRESH);
    SetFocus(refresh);
    pump_ms(300);
    print_env_info("panel_selected", panel);
    CHECK(GetFocus() == refresh, "refresh button has keyboard focus");
    check_panel_geometry(panel, "panel_selected");
    check_dialog_children(panel, "panel_selected");
    CHECK(capture_window(panel, L"panel_selected"), "capture panel_selected");
    g_vis_armed = true;
    g_vis_target = (HWND)SendMessageW(list, LB_GETITEMDATA, 0, 0);
    ZeroMemory(&g_vis_status, sizeof(g_vis_status));
    g_vis_status.active = 1;
    g_vis_status.ok = 1;
    SendMessageW(panel, WM_JYB_PANEL_UPDATE, 0, 0);
    pump_ms(150);
    CHECK(capture_window(panel, L"panel_armed"), "capture panel_armed");
    g_vis_armed = false;
    g_vis_target = NULL;
    ZeroMemory(&g_vis_status, sizeof(g_vis_status));
    DestroyWindow(panel);
    pump_ms(250);
    destroy_fake_windows();

    // 2b) Fourth-round duplicate identity screenshots (four groups, reorder before/after).
    {
        const wchar_t* fixtures[4] = { L"r4_same_app", L"r4_diff_app", L"r4_long_cn", L"r4_reorder" };
        wchar_t long_title[300];
        for (int sc = 0; sc < 4; sc++) {
            write_fixture(fixtures[sc], NULL, ini);
            ZeroMemory(&ctx, sizeof(ctx));
            ctx.instance = inst;
            config_load(&ctx);
            notify_init(&ctx);
            create_r4_windows(sc, long_title);
            panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL, dlg_proc, (LPARAM)&ctx);
            ctx.panel_ctx.panel_hwnd = panel;
            ShowWindow(panel, SW_SHOW);
            SetForegroundWindow(panel);
            pump_ms(350);
            HWND list = GetDlgItem(panel, IDC_WINDOWS);
            CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 2, "round4 duplicate fixture lists two windows");
            wchar_t item0[1024] = { 0 }, item1[1024] = { 0 };
            SendMessageW(list, LB_GETTEXT, 0, (LPARAM)item0);
            SendMessageW(list, LB_GETTEXT, 1, (LPARAM)item1);
            HWND h0 = (HWND)SendMessageW(list, LB_GETITEMDATA, 0, 0);
            HWND h1 = (HWND)SendMessageW(list, LB_GETITEMDATA, 1, 0);
            if (sc == 0) {
                CHECK(item0[0] == L'[' && item1[0] == L'[' && wcscmp(item0, item1) != 0 &&
                      wcsstr(item0, L"示例应用A.exe") != NULL &&
                      wcsstr(item0, L"位置 100,120") != NULL &&
                      wcsstr(item1, L"位置 420,120") != NULL,
                      "same-app same-title screenshot rows show app and distinct positions");
            }
            else if (sc == 1) {
                CHECK(wcsstr(item0, L"示例应用A.exe") != NULL &&
                      wcsstr(item1, L"示例应用B.exe") != NULL &&
                      wcsstr(item0, L"位置 100,120") != NULL &&
                      wcsstr(item1, L"位置 100,120") != NULL &&
                      wcscmp(item0, item1) != 0,
                      "different-app same-title screenshot rows show distinct apps");
            }
            else if (sc == 2) {
                CHECK(item0[0] == L'[' && item1[0] == L'[' &&
                      wcsstr(item0, long_title) != NULL && wcsstr(item1, long_title) != NULL &&
                      wcscmp(item0, item1) != 0,
                      "long Chinese duplicate screenshot keeps visible prefix before full title");
            }
            else {
                CHECK(wcsstr(item0, L"位置 100,120") != NULL &&
                      wcsstr(item1, L"位置 420,120") != NULL,
                      "reorder fixture initial positions match order");
            }
            SendMessageW(list, LB_SETCURSEL, 1, 0);
            SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
            SetFocus(GetDlgItem(panel, IDC_REFRESH));
            pump_ms(250);
            if (sc == 0) CHECK(capture_window(panel, L"r4_dup_same_app"), "capture same-app duplicate");
            else if (sc == 1) CHECK(capture_window(panel, L"r4_dup_diff_app"), "capture different-app duplicate");
            else if (sc == 2) CHECK(capture_window(panel, L"r4_dup_long_cn"), "capture long Chinese duplicate");
            else {
                CHECK(capture_window(panel, L"r4_dup_order_before"), "capture duplicate order before");
                g_list_windows[0] = h1;
                g_list_windows[1] = h0;
                SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_REFRESH, BN_CLICKED),
                             (LPARAM)GetDlgItem(panel, IDC_REFRESH));
                SendMessageW(list, LB_GETTEXT, 0, (LPARAM)item0);
                SendMessageW(list, LB_GETTEXT, 1, (LPARAM)item1);
                CHECK((HWND)SendMessageW(list, LB_GETITEMDATA, 0, 0) == h1 &&
                      (HWND)SendMessageW(list, LB_GETITEMDATA, 1, 0) == h0 &&
                      wcsstr(item0, L"位置 420,120") != NULL &&
                      wcsstr(item1, L"位置 100,120") != NULL,
                      "reordered duplicate rows keep position labels attached to HWND");
                SendMessageW(list, LB_SETCURSEL, 0, 0);
                SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
                SetFocus(GetDlgItem(panel, IDC_REFRESH));
                pump_ms(250);
                CHECK(capture_window(panel, L"r4_dup_reordered"), "capture duplicate order after");
            }
            DestroyWindow(panel);
            pump_ms(200);
            destroy_fake_windows();
        }
    }

    // 2c) Fifth-round state screenshots: applying, switch failure, stopped reopen.
    {
        write_fixture(L"r5_states", NULL, ini);
        ZeroMemory(&ctx, sizeof(ctx));
        ctx.instance = inst;
        config_load(&ctx);
        notify_init(&ctx);
        g_vis_armed = false;
        g_vis_target = NULL;
        g_vis_reject_arm = false;
        ZeroMemory(&g_vis_status, sizeof(g_vis_status));
        g_list_window_count = 0;
        clear_fake_apps();
        g_list_windows[g_list_window_count++] =
            r4_popup(L"窗口 A", 80, 120, 4701, L"示例应用A.exe");
        g_list_windows[g_list_window_count++] =
            r4_popup(L"窗口 B", 320, 120, 4702, L"示例应用B.exe");
        panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL,
                                   dlg_proc, (LPARAM)&ctx);
        ctx.panel_ctx.panel_hwnd = panel;
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        pump_ms(350);
        HWND list = GetDlgItem(panel, IDC_WINDOWS);
        HWND apply = GetDlgItem(panel, IDC_APPLY_CHANGE);
        wchar_t st[1024] = { 0 }, hint[512] = { 0 }, sum[256] = { 0 };
        CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 2, "r5 state fixture lists two windows");
        SendMessageW(list, LB_SETCURSEL, 0, 0);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
        pump_ms(150);
        /* 模拟 worker 尚未返回成功：active+pending，ok=0。 */
        g_vis_status.active = 1;
        g_vis_status.pending = 1;
        g_vis_status.ok = 0;
        g_vis_status.fail = 0;
        notify_refresh_status(&ctx);
        pump_ms(150);
        GetDlgItemTextW(panel, IDC_PROTECT_STATUS, st, 1024);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint, 512);
        GetDlgItemTextW(panel, IDC_SUMMARY_HINT, sum, 256);
        CHECK(wcscmp(hint, L"正在应用，请稍候") == 0 &&
              wcsstr(sum, L"处理中 1 个") != NULL &&
              wcsstr(st, L"当前操作") == NULL && wcsstr(st, L"当前有效保护") == NULL &&
              wcsstr(hint, L"成功") == NULL,
              "r5 applying follows two-line contract and never claims success");
        SetFocus(apply);
        pump_ms(100);
        CHECK(GetFocus() == apply && IsWindowEnabled(apply) &&
              (GetWindowLongPtrW(apply, GWL_STYLE) & WS_TABSTOP) != 0,
              "r5 applying apply button focusable and reachable");
        check_dialog_children(panel, "r5_applying");
        CHECK(capture_window(panel, L"r5_applying"), "capture r5_applying");

        // Confirm A success, select B, reject B attempt while A stays effective.
        g_vis_status.ok = 1;
        g_vis_status.fail = 0;
        notify_refresh_status(&ctx);
        pump_ms(150);
        SendMessageW(list, LB_SETCURSEL, 1, 0);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
        g_vis_reject_arm = true;
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
        g_vis_reject_arm = false;
        pump_ms(250);
        GetDlgItemTextW(panel, IDC_PROTECT_STATUS, st, 1024);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint, 512);
        GetDlgItemTextW(panel, IDC_SUMMARY_HINT, sum, 256);
        CHECK(wcscmp(hint, L"此窗口应用失败，请重试") == 0 &&
              wcsstr(st, L"失败原因") != NULL && wcsstr(st, L"无法保护所选窗口") != NULL &&
              wcsstr(sum, L"已应用 1 个") != NULL &&
              wcsstr(st, L"当前操作") == NULL && wcsstr(st, L"当前有效保护") == NULL,
              "r5 switch failure: line1 B retry, detail reason, summary keeps A applied");
        SetFocus(apply);
        pump_ms(100);
        CHECK(GetFocus() == apply && IsWindowEnabled(apply) &&
              (GetWindowLongPtrW(apply, GWL_STYLE) & WS_TABSTOP) != 0,
              "r5 switch-failure apply button focusable and reachable");
        check_dialog_children(panel, "r5_switch_failed");
        CHECK(capture_window(panel, L"r5_switch_failed"), "capture r5_switch_failed");

        // Stop confirmed, hide/reopen: stopped state, selection cleared, refresh focus.
        SendMessageW(list, LB_SETCURSEL, 0, 0);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_APPLY_CHANGE, BN_CLICKED), (LPARAM)apply);
        pump_ms(200);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint, 512);
        CHECK(wcscmp(hint, L"已停止") == 0,
              "r5 stop click immediately shows stopped first line");
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        pump_ms(400);
        HWND refresh = GetDlgItem(panel, IDC_REFRESH);
        GetDlgItemTextW(panel, IDC_PROTECT_STATUS, st, 1024);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint, 512);
        GetDlgItemTextW(panel, IDC_SUMMARY_HINT, sum, 256);
        CHECK(SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR &&
              IsWindowEnabled(apply) == FALSE &&
              wcscmp(hint, L"尚未选择窗口") == 0 &&
              wcscmp(sum, L"选择窗口后点击应用") == 0 &&
              wcsstr(st, L"当前操作") == NULL,
              "r5 reopen after stop clears selection and shows no-selection two-line copy");
        CHECK(GetFocus() == refresh, "r5 stopped reopen focus is visible refresh tabstop");
        check_dialog_children(panel, "r5_stopped_reopen");
        CHECK(capture_window(panel, L"r5_stopped_reopen"), "capture r5_stopped_reopen");
        DestroyWindow(panel);
        pump_ms(200);
        destroy_fake_windows();
    }

    // 2d) Fullscreen scope long-copy visual check: reason + remaining applied count.
    {
        write_fixture(L"r7_scope", NULL, ini);
        ZeroMemory(&ctx, sizeof(ctx));
        ctx.instance = inst;
        config_load(&ctx);
        notify_init(&ctx);
        g_vis_armed = true;
        g_vis_reject_arm = false;
        g_list_window_count = 0;
        clear_fake_apps();
        g_list_windows[g_list_window_count++] = r4_popup(L"窗口 A", 80, 120, 4801, L"示例应用A.exe");
        g_vis_target = g_list_windows[0];
        ZeroMemory(&g_vis_status, sizeof(g_vis_status));
        g_vis_status.active = 1;
        g_vis_status.ok = 1;
        ZeroMemory(&g_vis_scope, sizeof(g_vis_scope));
        g_vis_scope.kind = GUARD_SCOPE_ORIGINAL_CLOSED;
        g_vis_scope.source_hwnd = g_vis_target;
        g_vis_scope.event_id = 1;
        panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL,
                                   dlg_proc, (LPARAM)&ctx);
        ctx.panel_ctx.panel_hwnd = panel;
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        pump_ms(350);
        notify_refresh_status(&ctx);
        pump_ms(200);
        wchar_t st[1024] = { 0 }, hint[512] = { 0 }, sum7[256] = { 0 };
        GetDlgItemTextW(panel, IDC_PROTECT_STATUS, st, 1024);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint, 512);
        GetDlgItemTextW(panel, IDC_SUMMARY_HINT, sum7, 256);
        CHECK(wcscmp(hint, L"原窗口已关闭，请核对全屏") == 0 &&
              wcsstr(sum7, L"请刷新列表并核对全屏窗口") != NULL &&
              wcsstr(sum7, L"已应用 1 个") != NULL &&
              wcsstr(st, L"原窗口已关闭") == NULL && wcsstr(st, L"当前操作") == NULL,
              "r7 scope copy on line1, guide+summary on line2, detail does not duplicate");
        struct notify_view sv;
        notify_get_view(&ctx, NULL, &sv);
        CHECK(sv.scope_kind == GUARD_SCOPE_ORIGINAL_CLOSED, "r7 scope state shared with tray view");
        check_dialog_children(panel, "r7_scope_closed");
        CHECK(capture_window(panel, L"r7_scope_closed"), "capture r7_scope_closed");
        ZeroMemory(&g_vis_scope, sizeof(g_vis_scope));
        DestroyWindow(panel);
        pump_ms(200);
        destroy_fake_windows();
    }

    // 2e) U8: announcement/update/diagnostic/failure coexist in detail area,
    // long mixed copy must not truncate or overlap at the current DPI.
    {
        write_fixture(L"r8_mixed", NULL, ini);
        ZeroMemory(&ctx, sizeof(ctx));
        ctx.instance = inst;
        config_load(&ctx);
        notify_init(&ctx);
        g_vis_armed = true;
        g_vis_reject_arm = false;
        g_list_window_count = 0;
        clear_fake_apps();
        g_list_windows[g_list_window_count++] =
            r4_popup(L"窗口 A", 80, 120, 4801, L"示例应用A.exe");
        g_vis_target = g_list_windows[0];
        ZeroMemory(&g_vis_status, sizeof(g_vis_status));
        g_vis_status.active = 2;
        g_vis_status.ok = 1;
        g_vis_status.fail = 1;
        g_vis_status.degraded_err = 8;
        panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL,
                                   dlg_proc, (LPARAM)&ctx);
        ctx.panel_ctx.panel_hwnd = panel;
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        pump_ms(350);
        HWND list8 = GetDlgItem(panel, IDC_WINDOWS);
        SendMessageW(list8, LB_SETCURSEL, 0, 0);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(IDC_WINDOWS, LBN_SELCHANGE), (LPARAM)list8);
        notify_operation_failed(&ctx, g_vis_target,
            L"无法保护所选窗口（分层窗口错误 8：sample.exe）；请确认窗口可捕获后重试或换选其他窗口。");
        notify_set_notice_text(L"公告：1.2.4 体验修复说明，包含较长的一行公告文本用于检查换行与截断表现。");
        notify_set_update_text(L"更新：发现新版本 1.2.4，可在网络空闲时下载并查看更新说明。");
        notify_set_diag_text(L"诊断包：已生成 diag-20261230.zip，可在诊断菜单导出并发送给支持人员。");
        notify_refresh_status(&ctx);
        pump_ms(250);
        wchar_t st8[1024] = { 0 }, hint8[512] = { 0 }, sum8[256] = { 0 };
        GetDlgItemTextW(panel, IDC_PROTECT_STATUS, st8, 1024);
        GetDlgItemTextW(panel, IDC_SCOPE_HINT, hint8, 512);
        GetDlgItemTextW(panel, IDC_SUMMARY_HINT, sum8, 256);
        CHECK(wcscmp(hint8, L"此窗口应用失败，请重试") == 0,
              "U8 line1 keeps selected-window failure wording");
        CHECK(wcsstr(sum8, L"已应用 1 个") != NULL && wcsstr(sum8, L"失败 1 个") != NULL,
              "U8 line2 keeps mixed roster summary");
        CHECK(wcsstr(st8, L"失败原因") != NULL && wcsstr(st8, L"公告：") != NULL &&
              wcsstr(st8, L"更新：") != NULL && wcsstr(st8, L"诊断包：") != NULL,
              "U8 detail area coexists failure reason, notice, update and diagnostic");
        CHECK(check_dialog_children(panel, "r8_mixed") >= 8,
              "U8 mixed long content lays out without clipping");
        CHECK(capture_window(panel, L"r8_mixed"), "capture r8_mixed");
        DestroyWindow(panel);
        pump_ms(200);
        destroy_fake_windows();
    }

    // 3) First upgrade / migration notice.
    const wchar_t* history =
        L"[Config]\r\nWhiteList=1\r\nMode=1\r\n"
        L"[Guard]\r\nLastArmed=1\r\nAutoRestore=1\r\nGlobalMode=1\r\nWhiteListExe=demo.exe\r\n";
    write_fixture(L"migration", history, ini);
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.instance = inst;
    config_load(&ctx);
    notify_init(&ctx);
    panel = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_CONTROL_PANEL), NULL, dlg_proc, (LPARAM)&ctx);
    ctx.panel_ctx.panel_hwnd = panel;
    ShowWindow(panel, SW_SHOW);
    SetForegroundWindow(panel);
    pump_ms(500);
    print_env_info("panel_migration", panel);
    check_dialog_children(panel, "panel_migration");
    CHECK(capture_window(panel, L"panel_migration"), "capture panel_migration");
    DestroyWindow(panel);
    pump_ms(250);

    // 4) Preferences dialog.
    write_fixture(L"prefs", NULL, ini);
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.instance = inst;
    config_load(&ctx);
    notify_init(&ctx);
    StringCchCopyW(ctx.background_path, MAX_PATH, L"C:\\示例路径\\背景.png");
    HWND prefs = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_PREFERENCES), NULL, preferences, (LPARAM)&ctx);
    ShowWindow(prefs, SW_SHOW);
    SetForegroundWindow(prefs);
    HWND save_btn = GetDlgItem(prefs, IDOK);
    SetFocus(save_btn);
    pump_ms(500);
    print_env_info("preferences", prefs);
    CHECK(GetFocus() == save_btn, "preferences save button has keyboard focus");
    check_dialog_children(prefs, "preferences");
    capture_window(prefs, L"preferences");
    DestroyWindow(prefs);
    pump_ms(250);

    // 5) Error feedback dialog.
    HANDLE th = CreateThread(NULL, 0, msgbox_thread, NULL, 0, NULL);
    HWND errwnd = NULL;
    for (int i = 0; i < 300 && errwnd == NULL; i++) {
        errwnd = FindWindowW(L"#32770", L"背景");
        if (!errwnd) Sleep(10);
    }
    if (errwnd) {
        pump_ms(400);
        capture_window(errwnd, L"error_feedback");
        PostMessageW(errwnd, WM_CLOSE, 0, 0);
    } else {
        printf("FAIL could not find error dialog\n");
        g_failed++;
    }
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }

    // Desktop size check at current DPI.
    RECT work;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        printf("INFO desktop workarea %ldx%ld dpi=%d\n", work.right - work.left,
               work.bottom - work.top, GetDeviceCaps(GetDC(NULL), LOGPIXELSX));
    }

    printf("test_visual: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
