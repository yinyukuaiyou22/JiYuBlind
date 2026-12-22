// Regression tests for main_window_proc.c + notify.c: tray/menu commands,
// duplicate instance message, close/exit, and late background callbacks.
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
BOOL WINAPI test_TrackPopupMenu(HMENU hmenu, UINT flags, int x, int y, int reserved,
                                HWND owner, LPRECT rect);
#define TrackPopupMenu test_TrackPopupMenu
#include "main_window_proc.c"
#undef TrackPopupMenu
#include "notify.c"
#include "guard.h"
#include "notify.h"
#include "safety.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_track_calls = 0;
static bool g_track_has_panel = false;
static bool g_track_has_stop = false;
static bool g_track_has_exit = false;
BOOL WINAPI test_TrackPopupMenu(HMENU hmenu, UINT flags, int x, int y, int reserved,
                                HWND owner, LPRECT rect) {
    (void)flags; (void)x; (void)y; (void)reserved; (void)owner; (void)rect;
    g_track_calls++;
    int n = hmenu ? GetMenuItemCount(hmenu) : 0;
    g_track_has_panel = g_track_has_stop = g_track_has_exit = false;
    for (int i = 0; i < n; i++) {
        UINT id = GetMenuItemID(hmenu, i);
        if (id == ID_CALL_PANEL) g_track_has_panel = true;
        if (id == 40032) g_track_has_stop = true;
        if (id == ID_TRAY_EXIT) g_track_has_exit = true;
    }
    return TRUE;
}

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- test doubles --------------------------------------------------------
static int g_diag_trigger_calls = 0;
static int g_update_trigger_calls = 0;
static int g_confirm_exit_calls = 0;
static int g_power_calls = 0;
static int g_session_calls = 0;
static int g_display_calls = 0;
static int g_tel_export_calls = 0;
static int g_tel_open_calls = 0;
static int g_guard_tick_calls = 0;
static int g_guard_kick_calls = 0;
static int g_guard_disarm_calls = 0;
static bool g_guard_armed = false;
static HWND g_guard_target = NULL;
static struct guard_status_snapshot g_guard_status;
static bool g_confirm_exit_result = true;

static UINT g_show_panel_msg = 0;

UINT safety_show_panel_message(void) {
    if (g_show_panel_msg == 0) g_show_panel_msg = RegisterWindowMessageW(L"JiYuBlind.ShowPanel");
    return g_show_panel_msg;
}
bool safety_confirm_exit(struct context* ctx, HWND owner) {
    (void)ctx; (void)owner;
    g_confirm_exit_calls++;
    return g_confirm_exit_result;
}
void safety_on_power(struct context* ctx, WPARAM wparam) { (void)ctx; (void)wparam; g_power_calls++; }
void safety_on_session(struct context* ctx, WPARAM wparam) { (void)ctx; (void)wparam; g_session_calls++; }
void safety_on_display_change(struct context* ctx) { (void)ctx; g_display_calls++; }
void safety_update_power(struct context* ctx) { (void)ctx; }

void diag_trigger_now(struct context* ctx) { (void)ctx; g_diag_trigger_calls++; }
void update_trigger_check(struct context* ctx) { (void)ctx; g_update_trigger_calls++; }
void tel_export_bundle(HWND owner) { (void)owner; g_tel_export_calls++; }
void tel_open_log_dir(void) { g_tel_open_calls++; }

void guard_tick(struct context* ctx) { (void)ctx; g_guard_tick_calls++; }
bool guard_is_armed(struct context* ctx) { (void)ctx; return g_guard_armed; }
int guard_target_count(struct context* ctx) { (void)ctx; return g_guard_armed ? 1 : 0; }
bool guard_is_target_armed(struct context* ctx, HWND hwnd) { (void)ctx; return g_guard_armed && hwnd == g_guard_target; }
HWND guard_target_hwnd(struct context* ctx) { (void)ctx; return g_guard_target; }
int guard_count(struct context* ctx) { (void)ctx; return g_guard_armed ? 1 : 0; }
HWND guard_hwnd_at(struct context* ctx, int index) { (void)ctx; return (index == 0 && g_guard_armed) ? g_guard_target : NULL; }
bool guard_disarm_window(struct context* ctx, HWND hwnd) {
    (void)ctx; (void)hwnd;
    g_guard_disarm_calls++;
    g_guard_armed = false;
    g_guard_target = NULL;
    return true;
}
bool guard_disarm_all(struct context* ctx) {
    (void)ctx;
    g_guard_disarm_calls++;
    g_guard_armed = false;
    g_guard_target = NULL;
    return true;
}
void guard_kick(struct context* ctx) { (void)ctx; g_guard_kick_calls++; }
void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (out) *out = g_guard_status;
}
void guard_get_target_status(struct context* ctx, HWND hwnd, struct guard_status_snapshot* out) {
    (void)ctx;
    if (!out) return;
    if (g_guard_armed && hwnd != NULL && hwnd == g_guard_target) *out = g_guard_status;
    else ZeroMemory(out, sizeof(*out));
}

// ---- helpers -------------------------------------------------------------
static LRESULT CALLBACK panel_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump_all(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
static void pump_for(DWORD ms) {
    DWORD end = GetTickCount() + ms;
    while ((LONG)(GetTickCount() - end) < 0) {
        pump_all();
        Sleep(10);
    }
}

static HWND make_window(const wchar_t* cls, WNDPROC proc, const wchar_t* title, void* param) {
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = cls;
    RegisterClassExW(&wc);
    return CreateWindowExW(0, cls, title, WS_POPUP, 0, 0, 100, 100, NULL, NULL,
                           wc.hInstance, param);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;

    struct context ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.instance = GetModuleHandleW(NULL);
    HWND main_wnd = make_window(L"JybTestLilith", lilith_wndproc, L"JiYuBlind", &ctx);
    CHECK(main_wnd != NULL, "main window created");
    ctx.window_hwnd = main_wnd;
    HWND panel = CreateWindowExW(0, L"STATIC", L"panel", WS_POPUP, 0, 0, 100, 100,
                                 NULL, NULL, ctx.instance, NULL);
    CHECK(panel != NULL, "panel window created");
    ctx.panel_ctx.panel_hwnd = panel;
    notify_init(&ctx);
    ShowWindow(main_wnd, SW_SHOW);
    ShowWindow(panel, SW_HIDE);

    // Tray double-click opens the panel.
    SendMessageW(main_wnd, WM_TRAYICON, 1001, WM_LBUTTONDBLCLK);
    CHECK(IsWindowVisible(panel) != FALSE, "tray double-click shows panel");
    ShowWindow(panel, SW_HIDE);
    pump_for(350); /* let the double-click trailing-up guard expire */

    // Single left click defers the menu until the double-click time; the timer
    // opens the tray menu with panel/stop/exit items (menu dispatch mocked).
    g_guard_armed = true;
    int track_before = g_track_calls;
    SendMessageW(main_wnd, WM_TRAYICON, 1001, WM_LBUTTONUP);
    pump_for(80);
    CHECK(g_track_calls == track_before, "single click menu waits for double-click time");
    pump_for(800);
    CHECK(g_track_calls == track_before + 1, "single click menu opens after timer delay");
    CHECK(g_track_has_panel && g_track_has_stop && g_track_has_exit,
          "tray menu contains panel, stop and exit items while armed");
    CHECK(IsWindowVisible(panel) == FALSE, "single click menu does not show panel");
    g_guard_armed = false;

    // Real double-click message sequence: up, dblclk, trailing up. Panel shows
    // and the deferred menu timer is suppressed.
    track_before = g_track_calls;
    SendMessageW(main_wnd, WM_TRAYICON, 1001, WM_LBUTTONUP);
    SendMessageW(main_wnd, WM_TRAYICON, 1001, WM_LBUTTONDBLCLK);
    SendMessageW(main_wnd, WM_TRAYICON, 1001, WM_LBUTTONUP);
    CHECK(IsWindowVisible(panel) != FALSE, "tray double-click sequence shows panel");
    pump_for(800);
    CHECK(g_track_calls == track_before, "double-click suppresses deferred single-click menu");
    ShowWindow(panel, SW_HIDE);

    // ID_CALL_PANEL opens the panel.
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_CALL_PANEL, 0), 0);
    CHECK(IsWindowVisible(panel) != FALSE, "ID_CALL_PANEL shows panel");
    ShowWindow(panel, SW_HIDE);

    // Duplicate instance broadcast shows the existing panel.
    SendMessageW(main_wnd, safety_show_panel_message(), 0, 0);
    CHECK(IsWindowVisible(panel) != FALSE, "duplicate instance shows panel");
    pump_all(); // free any posted balloon allocation

    // Hide/show main floating window commands.
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_HIDE, 0), 0);
    CHECK(IsWindowVisible(main_wnd) == FALSE, "ID_HIDE hides floating window");
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_SHOW_MAIN_WINDOW, 0), 0);
    CHECK(IsWindowVisible(main_wnd) != FALSE, "ID_SHOW_MAIN_WINDOW shows floating window");

    // Panel/menu commands share the same handlers.
    g_diag_trigger_calls = g_update_trigger_calls = 0;
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_CHECK_UPDATE_NOW, 0), 0);
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_DIAG_UPLOAD_NOW, 0), 0);
    pump_all();
    CHECK(g_update_trigger_calls == 1, "ID_CHECK_UPDATE_NOW triggers update check");
    CHECK(g_diag_trigger_calls == 1, "ID_DIAG_UPLOAD_NOW triggers diagnostics");
    g_tel_export_calls = g_tel_open_calls = 0;
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_DIAG_EXPORT, 0), 0);
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_DIAG_OPEN_LOG, 0), 0);
    CHECK(g_tel_export_calls == 1 && g_tel_open_calls == 1, "diagnostic menu commands forwarded");

    // System events are forwarded to safety/guard handlers.
    SendMessageW(main_wnd, WM_POWERBROADCAST, 0, 0);
    SendMessageW(main_wnd, WM_WTSSESSION_CHANGE, 0, 0);
    SendMessageW(main_wnd, WM_DISPLAYCHANGE, 0, 0);
    SendMessageW(main_wnd, WM_SETTINGCHANGE, 0, 0);
    CHECK(g_power_calls == 1 && g_session_calls == 1 && g_display_calls == 1, "system events forwarded");
    g_guard_armed = true;
    g_guard_target = (HWND)(uintptr_t)0x1234;
    ZeroMemory(&g_guard_status, sizeof(g_guard_status));
    g_guard_status.active = 1;
    g_guard_status.ok = 1;
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(40032, 0), 0);
    CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false, "stop-protection command disarms guard");
    struct notify_view view;
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.state == NOTIFY_VIEW_STOPPED, "ID_STOP_PROTECT confirms stopped state via message dispatch");
    // A late stale success snapshot must not revive the old protected state.
    g_guard_status.active = 1;
    g_guard_status.ok = 1;
    SendMessageW(main_wnd, WM_JYB_STATUS, 0, 0);
    pump_all();
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.state == NOTIFY_VIEW_STOPPED, "late stale status after tray stop stays stopped");
    // Repeated stop command must not execute stop again.
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(40032, 0), 0);
    CHECK(g_guard_disarm_calls == 1, "repeated ID_STOP_PROTECT executes stop only once");
    CHECK(g_guard_kick_calls == 1, "setting change kicks guard");

    // Status notification updates panel without crashing or opening a second panel.
    notify_set_update_text(L"正在检查更新…");
    notify_set_diag_text(L"诊断包上传失败");
    pump_all();
    CHECK(IsWindowVisible(panel) != FALSE, "status refresh does not change panel visibility");

    // Background callback arriving while closing must not crash; destroy window
    // first and let queued messages drain / late calls return safely.
    notify_balloon_async(&ctx, L"JiYuBlind", L"late callback", NIIF_INFO);
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(ID_TRAY_EXIT, 0), 0);
    CHECK(g_confirm_exit_calls == 1, "exit goes through safety_confirm_exit");
    g_confirm_exit_result = false;
    // Window is already destroyed after confirmed exit; late notifications are harmless.
    notify_balloon_async(&ctx, L"JiYuBlind", L"after destroy", NIIF_WARNING);
    notify_set_update_text(L"late update");
    notify_refresh_status(&ctx);
    pump_all();
    CHECK(IsWindow(main_wnd) == FALSE, "confirmed exit destroys main window");
    g_confirm_exit_result = true;
    notify_shutdown();
    // Calls after shutdown must also be safe.
    notify_set_update_text(L"after shutdown");
    notify_balloon_async(&ctx, L"JiYuBlind", L"after shutdown", NIIF_INFO);
    pump_all();
    CHECK(1, "late background callbacks after destroy/shutdown do not crash");

    // Short-circuit avoid double-destroy: panel is a separate top-level window.
    DestroyWindow(panel);
    printf("test_tray: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
