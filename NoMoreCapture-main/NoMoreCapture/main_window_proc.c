#include "context.h"
#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

enum {
    f_a = 0, // 捕获
    f_b = 1, // 是否是类名
    f_c = 2, // 是否是白名单模式
    f_d = 3, // 是否是透明模式
    f_e = 4, // 是否开启老板键
    f_f = 5, // 是否已经注册热键
    f_g = 6, // 是否开启保存
    f_h = 7
};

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
    /* 第二个实例被拉起时广播过来的消息：弹出已有实例的面板并提示 */
    if (msg == safety_show_panel_message()) {
        struct context* dup_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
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
                ShowWindow(ptr_ctx->window_hwnd, SW_SHOW);
                //双击
                break;
            }
            case WM_LBUTTONUP: {
                show_tray_pop_menu(ptr_ctx);
                //左键
                break;
            }
            case WM_RBUTTONUP: {
                show_tray_pop_menu(ptr_ctx);
                //右键
                break;
            }
            }
        }
        return 0;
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
            // TODO:加一个更精良的UI
            const wchar_t* help_text =
                L"【JiYuBlind - 使用手册】\n\n"
                L"1.目标捕获\n"
                L"按住控制面板上的雷达图标拖动到目标窗口释放，即可自动识别窗口并添加到白名单列表中。\n\n"
                L"2.捕获模式设置\n"
                L"• 白名单模式：仅对列表内添加的窗口生效防截图/录屏。\n"
                L"• 全局模式：关闭白名单后，强制注入并隐藏除系统核心进程外的所有窗口。\n"
                L"• 穿透模式：开启时，截图/录屏中该窗口完全不显示(WDA_EXCLUDEFROMCAPTURE)；关闭时，显示为纯黑块(WDA_MONITOR)。\n\n"
                L"3.老板键功能\n"
                L"4.设置热键后（注意避开系统保留按键如F12），按下即可一键隐藏/显示目标窗口，同时隐藏 JiYuBlind 软件自身界面。\n\n"
                L"5.注入安全提示\n"
                L"为了防止系统崩溃黑屏，JiYuBlind 已自动屏蔽对 explorer.exe、dwm.exe 等系统核心进程的注入。\n\n"
                L"6.实验功能：替换画面（托盘菜单开启）\n"
                L"开启后，受保护窗口在截图/录屏里会被替换成一张预备图（默认是启动时抓的桌面快照），你自己的屏幕完全不受影响。\n"
                L"注意：只覆盖走 BitBlt / DXGI 桌面复制的抓屏；走 WGC 或自带驱动的录屏可能绕过。";
            MessageBoxW(hwnd, help_text, L"JiYuBlind 帮助", MB_OK | MB_ICONINFORMATION);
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
        case ID_TOGGLE_DECOY: {
            /* 实验功能：替换画面。默认关闭，每次开启都会提示风险 */
            if (ptr_ctx->decoy.active) {
                decoy_enable(ptr_ctx, false);
                ptr_ctx->decoy.mode = 0;
            }
            else {
                if (MessageBoxW(hwnd,
                    L"「替换画面」是实验功能：\n\n"
                    L"· 只影响截图/录屏结果，你自己的屏幕不受影响\n"
                    L"· 仅在受保护窗口的区域生效，其余区域仍是真实画面\n"
                    L"· 部分录屏软件（走 WGC 或自带驱动的）可能绕过\n"
                    L"· 未指定图片时，会自动抓一张当前桌面作为替身\n\n"
                    L"确定开启吗？",
                    L"JiYuBlind - 实验功能", MB_YESNO | MB_ICONWARNING) == IDYES) {
                    ptr_ctx->decoy.mode = 1;
                    if (!decoy_enable(ptr_ctx, true)) {
                        MessageBoxW(hwnd, L"替身画面启动失败（可能是不支持的系统版本）",
                                    L"JiYuBlind", MB_OK | MB_ICONERROR);
                    }
                }
            }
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
    case WM_HOTKEY: {
        if (wparam == HOTKEY_ID) {
            struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            if (ptr_ctx != NULL) {
                // 修正 1：检查 f_e (老板键是否启用)，而不是 2 (白名单模式)
                if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_e) != 0) {

                    // 修正 2：使用独立变量维护状态，每次取反
                    ptr_ctx->panel_ctx.is_boss_key_hidden = !ptr_ctx->panel_ctx.is_boss_key_hidden;
                    int show_cmd = ptr_ctx->panel_ctx.is_boss_key_hidden ? SW_HIDE : SW_SHOW;

                    // 修正 3：隐藏目标窗口（仅针对白名单模式生效，因为全局模式不知道目标是谁）
                    if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0) {
                        int n_entry = guard_count(ptr_ctx);
                        for (int i = 0; i < n_entry; i++) {
                            HWND target_hwnd = guard_hwnd_at(ptr_ctx, i);
                            if (target_hwnd != NULL && IsWindow(target_hwnd)) {
                                ShowWindow(target_hwnd, show_cmd);
                            }
                        }
                    }

                    // 隐藏 Lilith 自己的 UI
                    ShowWindow(ptr_ctx->window_hwnd, show_cmd);
                    if (ptr_ctx->panel_ctx.panel_hwnd) {
                        ShowWindow(ptr_ctx->panel_ctx.panel_hwnd, show_cmd);
                    }
                }
            }
        }
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    return 0;
}