// Regression tests for main_window_proc.c + notify.c: tray/menu commands,
// duplicate instance message, close/exit, and late background callbacks.
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
BOOL WINAPI test_TrackPopupMenu(HMENU hmenu, UINT flags, int x, int y, int reserved,
                                HWND owner, LPRECT rect);
BOOL WINAPI test_Shell_NotifyIconW(DWORD cmd, PNOTIFYICONDATAW data);
#define TrackPopupMenu test_TrackPopupMenu
#include "main_window_proc.c"
#undef TrackPopupMenu
#define Shell_NotifyIconW test_Shell_NotifyIconW
#include "notify.c"
#undef Shell_NotifyIconW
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
static int g_tray_popup_count = 0;
static wchar_t g_tray_popup_text[320];
static int g_tray_tip_count = 0;
static wchar_t g_tray_tip[160];
static int g_tray_info_requests = 0;
static int g_tray_info_displayed = 0;
static bool g_shell_suppress_info = false;
BOOL WINAPI test_Shell_NotifyIconW(DWORD cmd, PNOTIFYICONDATAW data) {
    (void)cmd;
    if (data != NULL) {
        if (data->uFlags & NIF_TIP) {
            g_tray_tip_count++;
            StringCchCopyW(g_tray_tip, ARRAYSIZE(g_tray_tip), data->szTip);
        }
        if (data->uFlags & NIF_INFO) {
            g_tray_info_requests++;
            g_tray_popup_count++;
            StringCchCopyW(g_tray_popup_text, ARRAYSIZE(g_tray_popup_text), data->szInfo);
            if (g_shell_suppress_info) return FALSE; /* 模拟系统通知被关闭 */
            g_tray_info_displayed++;
        }
    }
    return TRUE;
}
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
static struct guard_scope_snapshot g_scope_snapshot;
static int g_display_mode = GUARD_DISPLAY_NORMAL;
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
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
    return true;
}
bool guard_disarm_all(struct context* ctx) {
    (void)ctx;
    g_guard_disarm_calls++;
    g_guard_armed = false;
    g_guard_target = NULL;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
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
void guard_get_scope_status(struct context* ctx, struct guard_scope_snapshot* out) {
    (void)ctx;
    if (out) *out = g_scope_snapshot;
}
void guard_scope_clear(struct context* ctx) {
    (void)ctx;
    ZeroMemory(&g_scope_snapshot, sizeof(g_scope_snapshot));
}
int guard_window_display_mode(HWND hwnd) { (void)hwnd; return g_display_mode; }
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
    ShowWindow(panel, SW_HIDE);

    // Background/non-interactive duplicate instance stays silent: no panel, no foreground.
    SendMessageW(main_wnd, safety_show_panel_message(), 0, SAFETY_SHOW_PANEL_SILENT);
    CHECK(IsWindowVisible(panel) == FALSE, "silent duplicate instance keeps panel hidden");
    pump_all();
    ShowWindow(panel, SW_SHOW); /* restore visible state for the following status-refresh check */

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
    struct notify_view view;
    g_scope_snapshot.kind = GUARD_SCOPE_UNJOINED_FULLSCREEN;
    g_scope_snapshot.candidate_hwnd = (HWND)(uintptr_t)0x5678;
    g_scope_snapshot.source_hwnd = g_guard_target;
    g_scope_snapshot.event_id = 7;
    notify_refresh_status(&ctx);
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.scope_kind == GUARD_SCOPE_UNJOINED_FULLSCREEN &&
          view.scope_candidate == (HWND)(uintptr_t)0x5678 && view.scope_event_id == 7,
          "tray/panel shared view carries active fullscreen scope state");
    g_scope_snapshot.kind = GUARD_SCOPE_UNCERTAIN;
    notify_refresh_status(&ctx);
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.scope_kind == GUARD_SCOPE_UNCERTAIN, "uncertain scope propagated to shared view");
    // Event recurrence within 60s: generic duplicate is deduped, forced new event still pops once.
    {
        const wchar_t* scope_msg = L"全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。";
        int before = g_tray_popup_count;
        notify_balloon_async(&ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_all();
        CHECK(g_tray_popup_count == before + 1 && wcsstr(g_tray_popup_text, L"全屏窗口尚未加入") != NULL,
              "tray pops one balloon for first scope event");
        notify_balloon_async(&ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_all();
        CHECK(g_tray_popup_count == before + 1,
              "tray generic same-text duplicate within 60s stays suppressed");
        notify_balloon_async_force(&ctx, L"JiYuBlind - 全屏范围提醒", scope_msg, NIIF_WARNING);
        pump_all();
        CHECK(g_tray_popup_count == before + 2 && wcsstr(g_tray_popup_text, L"全屏窗口尚未加入") != NULL,
              "tray forced recurrence within 60s pops once and is not swallowed");
    }
    // ---- U3: tray tooltip count summary for mixed success/failure/pending ----
    g_scope_snapshot.kind = GUARD_SCOPE_NONE;
    g_guard_status.active = 2; g_guard_status.ok = 1;
    g_guard_status.fail = 1; g_guard_status.pending = 0;
    notify_refresh_status(&ctx);
    CHECK(wcsstr(g_tray_tip, L"已应用 1，失败 1") != NULL,
          "U3 tray tooltip shows applied/failed counts");
    g_guard_status.active = 3; g_guard_status.pending = 1;
    notify_refresh_status(&ctx);
    CHECK(wcsstr(g_tray_tip, L"已应用 1，处理中 1，失败 1") != NULL,
          "U3 tray tooltip shows applied/pending/failed counts");
    g_guard_status.active = 2; g_guard_status.ok = 0;
    g_guard_status.fail = 2; g_guard_status.pending = 0;
    notify_refresh_status(&ctx);
    CHECK(wcscmp(g_tray_tip, L"JiYuBlind - 失败 2，请重试") == 0,
          "U3 tray tooltip all-failed global wording");
    g_guard_status.active = 1; g_guard_status.ok = 1; g_guard_status.fail = 0;
    g_guard_status.pending = 0;

    // ---- U6: system notifications suppressed: request counted, view remains queryable ----
    g_scope_snapshot.kind = GUARD_SCOPE_UNJOINED_FULLSCREEN;
    g_scope_snapshot.event_id = 9;
    notify_refresh_status(&ctx);
    g_shell_suppress_info = true;
    int req_before_suppress = g_tray_info_requests;
    int disp_before_suppress = g_tray_info_displayed;
    notify_balloon_async_force(&ctx, L"JiYuBlind", L"U6 suppressed request", NIIF_WARNING);
    pump_all();
    CHECK(g_tray_info_requests == req_before_suppress + 1 &&
          g_tray_info_displayed == disp_before_suppress,
          "U6 suppressed system balloon is requested but not displayed");
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.scope_kind == GUARD_SCOPE_UNJOINED_FULLSCREEN,
          "U6 shared view keeps scope state while system notifications are suppressed");
    g_shell_suppress_info = false;
    g_scope_snapshot.kind = GUARD_SCOPE_NONE;

    int balloons_before_stop = g_tray_popup_count;
    SendMessageW(main_wnd, WM_COMMAND, MAKEWPARAM(40032, 0), 0);
    CHECK(g_guard_disarm_calls == 1 && g_guard_armed == false, "stop-protection command disarms guard");
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.state == NOTIFY_VIEW_STOPPED && view.scope_kind == GUARD_SCOPE_NONE,
          "ID_STOP_PROTECT confirms stopped state and clears scope reminder via message dispatch");
    CHECK(wcsstr(g_tray_tip, L"JiYuBlind - 已停止") != NULL,
          "U1/U7 tray tooltip shows stopped after active stop");
    // A late stale success snapshot must not revive the old protected state.
    g_guard_status.active = 1;
    g_guard_status.ok = 1;
    SendMessageW(main_wnd, WM_JYB_STATUS, 0, 0);
    pump_all();
    notify_get_view(&ctx, NULL, &view);
    CHECK(view.state == NOTIFY_VIEW_STOPPED, "late stale status after tray stop stays stopped");
    CHECK(g_tray_popup_count == balloons_before_stop,
          "U1/U7 stop and stale refresh produce zero new balloons");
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
