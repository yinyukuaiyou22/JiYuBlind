// Regression tests for main.c startup order and guard.lock lifecycle.
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable:4273)

#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

// Stub Win32 entry points used by wWinMain.
BOOL WINAPI test_InitCommonControlsEx(const INITCOMMONCONTROLSEX*);
ATOM WINAPI test_RegisterClassExW(const WNDCLASSEXW*);
HWND WINAPI test_CreateWindowExW(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int,
                                 HWND, HMENU, HINSTANCE, LPVOID);
BOOL WINAPI test_WTSRegisterSessionNotification(HWND, DWORD);
HDC WINAPI test_CreateCompatibleDC(HDC);
HGDIOBJ WINAPI test_SelectObject(HDC, HGDIOBJ);
BOOL WINAPI test_UpdateLayeredWindow(HWND, HDC, POINT*, SIZE*, HDC, POINT*, COLORREF,
                                     BLENDFUNCTION*, DWORD);
BOOL WINAPI test_ShowWindow(HWND, int);
BOOL WINAPI test_GetMessageW(LPMSG, HWND, UINT, UINT);
BOOL WINAPI test_IsDialogMessageW(HWND, LPMSG);
BOOL WINAPI test_TranslateMessage(const MSG*);
LRESULT WINAPI test_DispatchMessageW(const MSG*);
void WINAPI test_InitializeCriticalSection(LPCRITICAL_SECTION);
void WINAPI test_DeleteCriticalSection(LPCRITICAL_SECTION);

#define InitCommonControlsEx test_InitCommonControlsEx
#define RegisterClassExW test_RegisterClassExW
#define CreateWindowExW test_CreateWindowExW
#define WTSRegisterSessionNotification test_WTSRegisterSessionNotification
#define CreateCompatibleDC test_CreateCompatibleDC
#define SelectObject test_SelectObject
#define UpdateLayeredWindow test_UpdateLayeredWindow
#define ShowWindow test_ShowWindow
#define GetMessageW test_GetMessageW
#define IsDialogMessageW test_IsDialogMessageW
#define TranslateMessage test_TranslateMessage
#define DispatchMessageW test_DispatchMessageW
#define InitializeCriticalSection test_InitializeCriticalSection
#define DeleteCriticalSection test_DeleteCriticalSection
#include "main.c"
#undef InitCommonControlsEx
#undef RegisterClassExW
#undef CreateWindowExW
#undef WTSRegisterSessionNotification
#undef CreateCompatibleDC
#undef SelectObject
#undef UpdateLayeredWindow
#undef ShowWindow
#undef GetMessageW
#undef IsDialogMessageW
#undef TranslateMessage
#undef DispatchMessageW
#undef InitializeCriticalSection
#undef DeleteCriticalSection

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- behaviour switches --------------------------------------------------
static int g_update_cli_rc = -1;
static bool g_single_ok = true;
static bool g_pending = false;
static bool g_lock_usable = true;

// ---- sequence recording --------------------------------------------------
static int g_seq = 0;
static int g_seq_init_cs = -1, g_seq_config = -1, g_seq_notify_status = -1;
static int g_seq_clean = -1, g_seq_delete_cs = -1, g_seq_panel_show = -1;
static int g_init_cs_calls = 0, g_delete_cs_calls = 0;
static HWND g_fake_window = (HWND)(ULONG_PTR)0x1111;
static HWND g_fake_panel = (HWND)(ULONG_PTR)0x2222;
static int g_show_events = 0;
static int g_mutex_calls = 0;
static int g_config_calls = 0;
static int g_clean_calls = 0;
static bool g_last_single_background = false;
static bool g_tray_ok = true;

static void enter_lock_checked(struct context* ctx, const char* where) {
    (void)where;
    if (!g_lock_usable) return;
    EnterCriticalSection(&ctx->guard.lock);
    LeaveCriticalSection(&ctx->guard.lock);
}

// ---- Win32 stubs ---------------------------------------------------------
BOOL WINAPI test_InitCommonControlsEx(const INITCOMMONCONTROLSEX* p) { (void)p; return TRUE; }
ATOM WINAPI test_RegisterClassExW(const WNDCLASSEXW* wc) { (void)wc; return 1; }
HWND WINAPI test_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style,
                                 int x, int y, int w, int h, HWND parent, HMENU menu,
                                 HINSTANCE inst, LPVOID param) {
    (void)ex; (void)cls; (void)title; (void)style; (void)x; (void)y; (void)w; (void)h;
    (void)parent; (void)menu; (void)inst; (void)param;
    return g_fake_window;
}
BOOL WINAPI test_WTSRegisterSessionNotification(HWND hwnd, DWORD flags) {
    (void)hwnd; (void)flags; return TRUE;
}
HDC WINAPI test_CreateCompatibleDC(HDC hdc) { (void)hdc; return (HDC)(ULONG_PTR)0x3333; }
HGDIOBJ WINAPI test_SelectObject(HDC dc, HGDIOBJ obj) { (void)dc; (void)obj; return NULL; }
BOOL WINAPI test_UpdateLayeredWindow(HWND hwnd, HDC dst, POINT* pt, SIZE* sz, HDC src,
                                     POINT* spt, COLORREF key, BLENDFUNCTION* blend, DWORD flags) {
    (void)hwnd; (void)dst; (void)pt; (void)sz; (void)src; (void)spt; (void)key;
    (void)blend; (void)flags;
    return TRUE;
}
BOOL WINAPI test_ShowWindow(HWND hwnd, int cmd) {
    g_show_events++;
    if (hwnd == g_fake_panel && cmd == SW_SHOW) g_seq_panel_show = ++g_seq;
    return TRUE;
}
BOOL WINAPI test_GetMessageW(LPMSG m, HWND hwnd, UINT a, UINT b) {
    (void)m; (void)hwnd; (void)a; (void)b;
    return FALSE; // immediately exit message loop
}
BOOL WINAPI test_IsDialogMessageW(HWND hwnd, LPMSG m) { (void)hwnd; (void)m; return FALSE; }
BOOL WINAPI test_TranslateMessage(const MSG* m) { (void)m; return TRUE; }
LRESULT WINAPI test_DispatchMessageW(const MSG* m) { (void)m; return 0; }
void WINAPI test_InitializeCriticalSection(LPCRITICAL_SECTION cs) {
    g_init_cs_calls++;
    g_seq_init_cs = ++g_seq;
    InitializeCriticalSection(cs);
    // guard.lock must be usable immediately after this init.
    EnterCriticalSection(cs);
    LeaveCriticalSection(cs);
}
void WINAPI test_DeleteCriticalSection(LPCRITICAL_SECTION cs) {
    g_delete_cs_calls++;
    g_seq_delete_cs = ++g_seq;
    DeleteCriticalSection(cs);
}

// ---- production module stubs --------------------------------------------
void out(const wchar_t* str, int opt) { (void)str; (void)opt; }

int update_try_command_line(void) { return g_update_cli_rc; }
bool safety_acquire_single_instance(struct context* ctx, bool background_mode) {
    g_mutex_calls++;
    g_last_single_background = background_mode;
    if (!g_single_ok) return false;
    if (ctx) ctx->safety.single_mutex = (HANDLE)(ULONG_PTR)0x4444;
    return true;
}
bool update_apply_pending_early(bool background_mode) { (void)background_mode; return g_pending; }
void config_load(struct context* ctx) {
    g_config_calls++;
    g_seq_config = ++g_seq;
    enter_lock_checked(ctx, "config_load");
}
bool tel_init(const wchar_t* url, const wchar_t* key, int mode) {
    (void)url; (void)key; (void)mode; return true;
}
void update_after_tel_init(struct context* ctx) { (void)ctx; ++g_seq; }
bool init_img_ctx(struct context* ctx) { (void)ctx; ++g_seq; return true; }
void load_ctx_basic(struct context* ctx) { (void)ctx; ++g_seq; }
void class_init(WNDCLASSEXW* cls, struct context* ctx) { (void)cls; (void)ctx; ++g_seq; }
bool init_panel(struct context* ctx) {
    ++g_seq;
    if (ctx) ctx->panel_ctx.panel_hwnd = g_fake_panel;
    return true;
}
bool init_bmi(struct context* ctx) { (void)ctx; ++g_seq; return true; }
bool add_tray_icon(struct context* ctx) { (void)ctx; ++g_seq; return g_tray_ok; }
void notify_init(struct context* ctx) { (void)ctx; ++g_seq; }
bool init_inject_ctx(struct inject_context* inject_ctx) {
    (void)inject_ctx;
    ++g_seq;
    return true;
}
bool guard_init(struct context* ctx) {
    ++g_seq;
    enter_lock_checked(ctx, "guard_init");
    return true;
}
void draw_png_with_premulitply_alpha(struct context* ctx) { (void)ctx; ++g_seq; }
void safety_init(struct context* ctx) { (void)ctx; ++g_seq; }
void update_init(struct context* ctx) { (void)ctx; ++g_seq; }
void diag_init(struct context* ctx) { (void)ctx; ++g_seq; }
void update_ui_ready(struct context* ctx) { (void)ctx; ++g_seq; }
void notify_refresh_status(struct context* ctx) {
    g_seq_notify_status = ++g_seq;
    enter_lock_checked(ctx, "notify_refresh_status");
}
void clean_context(struct context* ctx) {
    g_clean_calls++;
    g_seq_clean = ++g_seq;
    enter_lock_checked(ctx, "clean_context");
}
void guard_get_status(struct context* ctx, struct guard_status_snapshot* out_) {
    (void)ctx;
    if (out_) ZeroMemory(out_, sizeof(*out_));
}
void guard_tick(struct context* ctx) { (void)ctx; }
void guard_kick(struct context* ctx) { (void)ctx; }
void guard_shutdown(struct context* ctx) { (void)ctx; }
void decoy_destroy(struct context* ctx) { (void)ctx; }
void update_shutdown(struct context* ctx) { (void)ctx; }
void diag_shutdown(struct context* ctx) { (void)ctx; }
void safety_shutdown(struct context* ctx) { (void)ctx; }
void notify_shutdown(void) {}
void tel_shutdown(void) {}

static void reset_test(void) {
    g_update_cli_rc = -1;
    g_single_ok = true;
    g_pending = false;
    g_lock_usable = true;
    g_seq = 0;
    g_seq_init_cs = g_seq_config = g_seq_notify_status = -1;
    g_seq_clean = g_seq_delete_cs = g_seq_panel_show = -1;
    g_init_cs_calls = g_delete_cs_calls = 0;
    g_show_events = 0;
    g_mutex_calls = g_config_calls = g_clean_calls = 0;
    g_last_single_background = false;
    g_tray_ok = true;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;

    // Helper update mode exits before mutex/config/UI.
    reset_test();
    g_update_cli_rc = 0;
    CHECK(wWinMain(NULL, NULL, NULL, SW_SHOW) == 0, "update helper mode returns 0");
    CHECK(g_mutex_calls == 0 && g_config_calls == 0 && g_init_cs_calls == 0,
          "update helper mode touches no mutex/config/UI");

    // Duplicate instance exits before config/UI.
    reset_test();
    g_single_ok = false;
    CHECK(wWinMain(NULL, NULL, NULL, SW_SHOW) == 0, "duplicate instance returns 0");
    CHECK(g_mutex_calls == 1 && g_config_calls == 0 && g_init_cs_calls == 0,
          "duplicate instance stops before config/UI");

    // Pending update exits before config/UI (after mutex).
    reset_test();
    g_pending = true;
    CHECK(wWinMain(NULL, NULL, NULL, SW_SHOW) == 0, "pending update returns 0");
    CHECK(g_mutex_calls == 1 && g_config_calls == 0 && g_init_cs_calls == 0,
          "pending update stops before config/UI");

    // Normal startup: guard.lock initialized first, used through startup and cleanup,
    // released only after clean_context; panel is shown at the end.
    reset_test();
    CHECK(wWinMain(NULL, NULL, NULL, SW_SHOW) == 0, "normal startup exits 0");
    CHECK(g_init_cs_calls == 1, "guard.lock initialized once");
    CHECK(g_delete_cs_calls == 1, "guard.lock deleted once");
    CHECK(g_seq_init_cs > 0 && g_seq_init_cs < g_seq_config, "lock initialized before config_load");
    CHECK(g_seq_notify_status > g_seq_config, "status refresh happens after config");
    CHECK(g_seq_panel_show > 0, "panel is shown during startup");
    CHECK(g_seq_clean > g_seq_panel_show, "cleanup after panel show");
    CHECK(g_seq_delete_cs > g_seq_clean, "lock released only after cleanup");
    CHECK(g_config_calls == 1 && g_clean_calls == 1, "config_load and cleanup each run once");
    CHECK(g_show_events >= 2, "floating window and panel are shown");
    CHECK(g_last_single_background == false, "interactive startup passes foreground mode to single instance");

    // ---- 后台/非交互启动：只驻留托盘，不显示任何自身窗口 ----
    CHECK(jyb_should_start_in_background(L"--background", SW_SHOW, true) == true,
          "explicit --background flag requests tray-only startup");
    CHECK(jyb_should_start_in_background(L"\"C:\\Program Files\\JiYuBlind\\JiYuBlind.exe\" --tray", SW_SHOW, true) == true,
          "--tray flag after quoted path requests tray-only startup");
    CHECK(jyb_should_start_in_background(L"--minimized", SW_SHOW, true) == true,
          "--minimized flag requests tray-only startup");
    CHECK(jyb_should_start_in_background(L"--backgrounding", SW_SHOW, true) == false,
          "flag match requires whole token");
    CHECK(jyb_should_start_in_background(L"", SW_SHOW, true) == false,
          "normal interactive startup stays visible");
    CHECK(jyb_should_start_in_background(NULL, SW_HIDE, true) == true,
          "SW_HIDE requests tray-only startup");
    CHECK(jyb_should_start_in_background(NULL, SW_SHOWMINIMIZED, true) == true,
          "SW_SHOWMINIMIZED requests tray-only startup");
    CHECK(jyb_should_start_in_background(NULL, SW_SHOWMINNOACTIVE, true) == true,
          "SW_SHOWMINNOACTIVE requests tray-only startup");
    CHECK(jyb_should_start_in_background(NULL, SW_SHOWNOACTIVATE, true) == true,
          "SW_SHOWNOACTIVATE requests tray-only startup");
    CHECK(jyb_should_start_in_background(NULL, SW_SHOW, false) == true,
          "non-interactive desktop requests tray-only startup");

    reset_test();
    CHECK(wWinMain(NULL, NULL, NULL, SW_HIDE) == 0, "background startup exits 0");
    CHECK(g_last_single_background == true, "hidden startup passes background flag to single instance");
    CHECK(g_show_events == 0, "hidden startup shows no own window and does not steal foreground");
    CHECK(g_config_calls == 1 && g_clean_calls == 1 && g_seq_clean > g_seq_config,
          "hidden startup still runs normal init/config/cleanup");

    reset_test();
    CHECK(wWinMain(NULL, NULL, (LPWSTR)L"--background", SW_SHOW) == 0, "--background startup exits 0");
    CHECK(g_last_single_background == true, "--background flag reaches single-instance handling");
    CHECK(g_show_events == 0, "--background startup never calls ShowWindow to show own windows");
    CHECK(g_config_calls == 1 && g_clean_calls == 1, "--background startup keeps normal functionality initialized");

    // 非交互桌面没有可用通知区域：后台启动不能因为托盘创建失败而退出。
    reset_test();
    g_tray_ok = false;
    CHECK(wWinMain(NULL, NULL, NULL, SW_HIDE) == 0, "background startup survives unavailable tray area");
    CHECK(g_show_events == 0, "tray-unavailable background startup still shows no own window");
    CHECK(g_config_calls == 1 && g_clean_calls == 1 && g_seq_clean > g_seq_config,
          "tray-unavailable background startup continues init and cleanup normally");

    printf("test_main: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
