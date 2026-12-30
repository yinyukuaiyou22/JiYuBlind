#include "context.h"
#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

/* 仅运行时追加到托盘/悬浮窗菜单；不改冻结的 resource.h/.rc */
#define ID_STOP_PROTECT 40032
#define TRAY_SINGLE_CLICK_TIMER 0x6A2E
static DWORD g_tray_last_dblclick = 0;

inline bool is_a_move_opt(int prev_x, int prev_y, int curr_x, int curr_y) {
    return (abs(prev_x - curr_x) > threshold) || (abs(prev_y - curr_y) > threshold);
}

void show_lilith_pop_menu(struct context* ptr_ctx,const POINT *pt_screen) {
    if (ptr_ctx == NULL || pt_screen == NULL) {
        return;
    }
    HMENU menu_handle = LoadMenuW(GetModuleHandleW(NULL), MAKEINTRESOURCE(IDR_LILITH_MENU));
    if (menu_handle != NULL) {
        HMENU sub_menu_handle = GetSubMenu(menu_handle, 0);
        if (sub_menu_handle != NULL) {
            AppendMenuW(sub_menu_handle, MF_SEPARATOR, 0, NULL);
            if (guard_is_armed(ptr_ctx)) {
                AppendMenuW(sub_menu_handle, MF_STRING, ID_STOP_PROTECT, L"停止保护");
            }
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_EXPORT, L"导出诊断包");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_OPEN_LOG, L"打开日志目录");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_UPLOAD_NOW, L"立即上传诊断包");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_CHECK_UPDATE_NOW, L"检查更新");
            SetForegroundWindow(ptr_ctx->window_hwnd);
            TrackPopupMenu(sub_menu_handle, TPM_RIGHTBUTTON | TPM_TOPALIGN | TPM_LEFTALIGN, pt_screen->x, pt_screen->y, 0, ptr_ctx->window_hwnd, NULL);
        }
        DestroyMenu(menu_handle);
    }
}

void show_tray_pop_menu(struct context *ptr_ctx) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU menu_handle = LoadMenuW(GetModuleHandleW(NULL), MAKEINTRESOURCE(IDR_TRAY_MENU));
    if (menu_handle != NULL) {
        HMENU sub_menu_handle = GetSubMenu(menu_handle, 0);
        if (sub_menu_handle != NULL) {
            AppendMenuW(sub_menu_handle, MF_SEPARATOR, 0, NULL);
            if (guard_is_armed(ptr_ctx)) {
                AppendMenuW(sub_menu_handle, MF_STRING, ID_STOP_PROTECT, L"停止保护");
            }
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_EXPORT, L"导出诊断包");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_OPEN_LOG, L"打开日志目录");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_DIAG_UPLOAD_NOW, L"立即上传诊断包");
            AppendMenuW(sub_menu_handle, MF_STRING, ID_CHECK_UPDATE_NOW, L"检查更新");
            SetForegroundWindow(ptr_ctx->window_hwnd);
            TrackPopupMenu(sub_menu_handle, TPM_RIGHTBUTTON | TPM_TOPALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, ptr_ctx->window_hwnd, NULL);
            PostMessage(ptr_ctx->window_hwnd, WM_NULL, 0, 0); // 神秘windows
        }
    }
}

LRESULT CALLBACK lilith_wndproc(
    HWND hwnd,
    UINT msg,
    WPARAM wparam,
    LPARAM lparam
) {
    /* 第二个实例被拉起时广播过来的消息：交互式重复启动才唤出已有实例的面板；
       后台/非交互重复启动带 SAFETY_SHOW_PANEL_SILENT，不显示、不抢前台。 */
    if (msg == safety_show_panel_message()) {
        struct context* dup_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (lparam == SAFETY_SHOW_PANEL_SILENT) {
            return 0;
        }
        if (dup_ctx != NULL) {
            if (dup_ctx->panel_ctx.panel_hwnd != NULL) {
                ShowWindow(dup_ctx->panel_ctx.panel_hwnd, SW_SHOW);
                SetForegroundWindow(dup_ctx->panel_ctx.panel_hwnd);
            }
            notify_balloon_now(dup_ctx, L"JiYuBlind", L"JiYuBlind 已在运行", NIIF_INFO);
        }
        return 0;
    }
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wparam == TRUE) {
            return 0;
        }
        break;
    case WM_NCCREATE: {
        CREATESTRUCT* ptr_cs = (CREATESTRUCT*)lparam;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)ptr_cs->lpCreateParams);
        return DefWindowProc(hwnd, msg, wparam, lparam);
    }
    case WM_NCHITTEST: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (ptr_ctx == NULL || ptr_ctx->bits == NULL) {
            return HTNOWHERE;
        }
        POINT pt = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        ScreenToClient(hwnd, &pt);
        if (pt.x < 0 || pt.y < 0 || pt.x >= ptr_ctx->img_x || pt.y >= ptr_ctx->img_y)
            return HTNOWHERE;

        BYTE* p = (BYTE*)ptr_ctx->bits + (pt.y * ptr_ctx->window_width + pt.x) * 4; // pt.y * width + pt.x
        BYTE alpha = p[3];         // 读DIB该像素的 Alpha
        // return (p[3] < 10) ? HTTRANSPARENT : HTCAPTION;
        return (p[3] < 10) ? HTTRANSPARENT : HTCLIENT;
    }
    case WM_LBUTTONDOWN: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (ptr_ctx == NULL) {
            return HTNOWHERE;
        }
        ptr_ctx->pt_mouse_down.x = GET_X_LPARAM(lparam);
        ptr_ctx->pt_mouse_down.y = GET_Y_LPARAM(lparam);
        ptr_ctx->is_mouse_down = true;
        SetCapture(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (ptr_ctx == NULL) {
            return HTNOWHERE;
        }
        if (ptr_ctx->is_mouse_down == true) {
            int curr_x = GET_X_LPARAM(lparam);
            int curr_y = GET_Y_LPARAM(lparam);
            if (is_a_move_opt(ptr_ctx->pt_mouse_down.x, ptr_ctx->pt_mouse_down.y, curr_x, curr_y) == true) {
                ptr_ctx->is_mouse_down = false;
                ReleaseCapture();
                SendMessage(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (ptr_ctx == NULL) {
            return HTNOWHERE;
        }
        if (ptr_ctx->is_mouse_down == true) {
            ptr_ctx->is_mouse_down = false;
            ReleaseCapture();
            POINT pt_screen = ptr_ctx->pt_mouse_down;
            ClientToScreen(hwnd, &pt_screen);
            show_lilith_pop_menu(ptr_ctx, &pt_screen);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (ptr_ctx == NULL) {
            return HTNOWHERE;
        }
        POINT pt_screen = { GET_X_LPARAM(lparam),GET_Y_LPARAM(lparam) };
        ClientToScreen(hwnd, &pt_screen);
        show_lilith_pop_menu(ptr_ctx, &pt_screen);
        return 0;
    }
    case WM_TRAYICON: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (wparam == 1001) { // 我滴图标
            switch (LOWORD(lparam)) {
            case WM_LBUTTONDBLCLK: {
                g_tray_last_dblclick = GetTickCount();
                KillTimer(hwnd, TRAY_SINGLE_CLICK_TIMER);
                ShowWindow(ptr_ctx->panel_ctx.panel_hwnd, SW_SHOW);
                SetForegroundWindow(ptr_ctx->panel_ctx.panel_hwnd);
                break;
            }
            case WM_LBUTTONUP: {
                /* 延后到双击判定时间之后再弹菜单，避免真实双击的第一下先弹出菜单。 */
                if (g_tray_last_dblclick != 0 &&
                    (DWORD)(GetTickCount() - g_tray_last_dblclick) < 300) break;
                KillTimer(hwnd, TRAY_SINGLE_CLICK_TIMER);
                if (SetTimer(hwnd, TRAY_SINGLE_CLICK_TIMER, GetDoubleClickTime(), NULL) == 0)
                    show_tray_pop_menu(ptr_ctx);
                break;
            }
            case WM_RBUTTONUP: {
                KillTimer(hwnd, TRAY_SINGLE_CLICK_TIMER);
                show_tray_pop_menu(ptr_ctx);
                //右键
                break;
            }
            }
        }
        return 0;
    }
    case WM_TIMER: {
        if (wparam == TRAY_SINGLE_CLICK_TIMER) {
            struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            KillTimer(hwnd, TRAY_SINGLE_CLICK_TIMER);
            if (ptr_ctx != NULL) show_tray_pop_menu(ptr_ctx);
            return 0;
        }
        break;
    }
    case WM_COMMAND: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        int wm_id = LOWORD(wparam);
        switch (wm_id) {
        case ID_ABOUT: {
            MessageBoxW(hwnd,
                L"开发者：Bad_Dream_UwU（原作者）\n\n"
                L"本项目基于以下开源项目修改而来：\n"
                L"https://github.com/lilith-is-all-you-need/NoMoreCapture\n\n"
                L"由银鱼分发，仅限个人使用，如有侵权请联系删除。",
                L"JiYuBlind - 关于", MB_OK | MB_ICONINFORMATION);
            break;
        }
        case ID_DIAG_EXPORT: {
            tel_export_bundle(hwnd);
            break;
        }
        case ID_DIAG_OPEN_LOG: {
            tel_open_log_dir();
            break;
        }
        case ID_DIAG_UPLOAD_NOW: {
            if (ptr_ctx != NULL) {
                diag_trigger_now(ptr_ctx);
                notify_balloon_async(ptr_ctx, L"JiYuBlind", L"正在上传诊断包…", NIIF_INFO);
            }
            break;
        }
        case ID_CHECK_UPDATE_NOW: {
            if (ptr_ctx != NULL) {
                update_trigger_check(ptr_ctx);
                notify_balloon_async(ptr_ctx, L"JiYuBlind", L"正在检查更新…", NIIF_INFO);
            }
            break;
        }
        case ID_HELP: {
            MessageBoxW(hwnd, L"在面板列表中选择一个窗口并点击“应用”，把该窗口加入保护名单；可继续选择其他窗口并点击“应用”，多个窗口会并行保护。\n"
                         L"选中已保护的窗口再次点击“取消保护”，只移除该窗口；从托盘菜单选择“停止保护”，停止全部受保护窗口。\n"
                         L"关闭面板不会退出程序，可从托盘菜单重新打开。",
                         L"JiYuBlind · 帮助", MB_OK | MB_ICONINFORMATION);
            break;
        }
        case ID_STOP_PROTECT: {
            if (ptr_ctx != NULL) {
                bool was_active = guard_is_armed(ptr_ctx) || guard_target_count(ptr_ctx) > 0;
                if (was_active) {
                    HWND target = guard_target_hwnd(ptr_ctx);
                    bool ok = guard_disarm_all(ptr_ctx);
                    bool confirmed = ok && !guard_is_armed(ptr_ctx);
                    if (confirmed) notify_operation_stopped(ptr_ctx);
                    else if (ok) notify_operation_stopping(ptr_ctx, target);
                    else notify_operation_stop_failed(ptr_ctx, L"无法停止保护，请重试。");
                }
                notify_refresh_status(ptr_ctx);
            }
            break;
        }
        case ID_EXIT: {
            SendMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        case ID_HIDE: {
            ShowWindow(hwnd, SW_HIDE);
            break;
        }
        case ID_SHOW_MAIN_WINDOW: {
            ShowWindow(hwnd, SW_SHOW);
            break;
        }
        case ID_TRAY_EXIT: {
            SendMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        case ID_CALL_PANEL: {
            ShowWindow(ptr_ctx->panel_ctx.panel_hwnd, SW_SHOW);
            break;
        }
        default:
            return DefWindowProc(hwnd, msg, wparam, lparam);
        }
        break;
    }
    case WM_DESTROY: {
        PostQuitMessage(0);
        return 0;
    }
    case WM_CLOSE: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (!safety_confirm_exit(ptr_ctx, hwnd)) {
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_JYB_NOTIFY:
    case WM_JYB_STATUS: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        notify_handle_message(ptr_ctx, msg, wparam, lparam);
        return 0;
    }
    case WM_GUARD_TICK: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        guard_tick(ptr_ctx);
        return 0;
    }
    case WM_POWERBROADCAST: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        safety_on_power(ptr_ctx, wparam);
        return 1;
    }
    case WM_WTSSESSION_CHANGE: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        safety_on_session(ptr_ctx, wparam);
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        safety_on_display_change(ptr_ctx);
        break;
    }
    case WM_SETTINGCHANGE: {
        struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        guard_kick(ptr_ctx);
        break;
    }
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    return 0;
}