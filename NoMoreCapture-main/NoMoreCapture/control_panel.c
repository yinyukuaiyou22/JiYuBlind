#include "lilith_is_all_you_need.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"

#define PANEL_MAX_LIST_WINDOWS 512
#define PANEL_STALE_HINT L"所选窗口已关闭；已清除选择，请刷新列表。"
#define PANEL_ARM_FAIL_HINT L"无法保护所选窗口；请刷新列表后重试。"
#define PANEL_HINT_SELECT L"选择一个窗口，点击“应用”加入保护；可继续添加其他窗口并行保护。"
#define PANEL_HINT_SELECTED L"点击“应用”保护此窗口；可继续选择其他窗口并行保护。"

struct panel_window_item {
    HWND hwnd;
    wchar_t title[512];
    wchar_t app[128];
    POINT pos;
};

struct panel_list_collect {
    struct panel_window_item* items;
    int count;
    int cap;
};

static bool g_stale_selection_hint = false;

static void panel_window_app_name(HWND hwnd, wchar_t* out, size_t cap) {
    DWORD pid = 0;
    if (out == NULL || cap == 0) return;
    out[0] = L'\0';
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == NULL) return;
    wchar_t path[MAX_PATH];
    DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
    if (QueryFullProcessImageNameW(proc, 0, path, &n) && n > 0) {
        const wchar_t* base = path;
        for (const wchar_t* p = path; *p != L'\0'; p++) {
            if (*p == L'\\' || *p == L'/') base = p + 1;
        }
        if (*base != L'\0') StringCchCopyW(out, cap, base);
    }
    CloseHandle(proc);
}

static void panel_window_base(const struct panel_window_item* item, wchar_t* out, size_t cap) {
    const wchar_t* app = item->app[0] != L'\0' ? item->app : L"未知应用";
    StringCchPrintfW(out, cap, L"[%ls · 位置 %ld,%ld]",
                     app, (long)item->pos.x, (long)item->pos.y);
}

static INT_PTR CALLBACK preferences(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    struct context* ctx = (struct context*)GetWindowLongPtrW(dlg, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        ctx = (struct context*)lp;
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        CheckDlgButton(dlg, IDC_AUTOSTART, ctx->autostart ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemInt(dlg, IDC_DIAG_INTERVAL, ctx->diag_interval_min, FALSE);
        SetDlgItemInt(dlg, IDC_BG_SCALE, ctx->scale_percent, FALSE);
        SetDlgItemTextW(dlg, IDC_BG_PATH, ctx->background_path);
        return TRUE;
    }
    if (msg != WM_COMMAND || !ctx) return FALSE;
    wchar_t file[MAX_PATH] = {0};
    switch (LOWORD(wp)) {
    case IDCANCEL:
        EndDialog(dlg, IDCANCEL);
        return TRUE;
    case IDC_DIAG_UPLOAD_NOW:
        SendMessageW(ctx->window_hwnd, WM_COMMAND, ID_DIAG_UPLOAD_NOW, 0);
        return TRUE;
    case IDC_BG_CHOOSE: {
        OPENFILENAMEW ofn = {0};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = dlg;
        ofn.lpstrFilter = L"图片文件\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tga\0所有文件\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) SetDlgItemTextW(dlg, IDC_BG_PATH, file);
        return TRUE;
    }
    case IDC_BG_PREVIEW:
    case IDOK: {
        BOOL valid;
        UINT scale = GetDlgItemInt(dlg, IDC_BG_SCALE, &valid, FALSE);
        if (!valid || scale < 5 || scale > 1000) {
            MessageBoxW(dlg, L"缩放比例应为 5% 至 1000%。", L"背景", MB_ICONWARNING);
            return TRUE;
        }
        GetDlgItemTextW(dlg, IDC_BG_PATH, file, MAX_PATH);
        if (LOWORD(wp) == IDC_BG_PREVIEW) {
            show_preview_window(file, scale);
            return TRUE;
        }
        UINT interval = GetDlgItemInt(dlg, IDC_DIAG_INTERVAL, &valid, FALSE);
        if (!valid || (interval && interval < 5) || interval > 1440) {
            MessageBoxW(dlg, L"请输入 5 至 1440 分钟，或输入 0 关闭自动上传。", L"诊断", MB_ICONWARNING);
            return TRUE;
        }
        bool background_changed = ctx->scale_percent != (int)scale || wcscmp(ctx->background_path, file);
        if (background_changed) {
            ctx->scale_percent = scale;
            StringCchCopyW(ctx->background_path, MAX_PATH, file);
            if (!rebuild_background(ctx)) {
                MessageBoxW(dlg, L"无法加载背景，请重新选择图片。", L"背景", MB_ICONWARNING);
                return TRUE;
            }
        }
        ctx->autostart = IsDlgButtonChecked(dlg, IDC_AUTOSTART) == BST_CHECKED;
        ctx->diag_interval_min = interval;
        if (!config_save_preferences(ctx)) {
            // config_save_preferences restored the committed fields, but not the bitmap.
            bool restored = !background_changed || rebuild_background(ctx);
            MessageBoxW(dlg, restored ? L"未能全部写入配置文件。请检查文件权限后重试。"
                                      : L"未能全部写入配置文件，原背景也未能恢复。请重新选择背景后重试。",
                        L"偏好设置", MB_ICONWARNING);
            return TRUE;
        }
        diag_reschedule(ctx);
        if (!safety_autostart_apply(ctx, ctx->autostart != 0)) {
            MessageBoxW(dlg, L"偏好设置已保存，但未能更改开机自启动。请检查系统权限后重试。",
                        L"偏好设置", MB_ICONWARNING);
        }
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    }
    return FALSE;
}

// Local preview only. Do not store titles, log them or resolve a process rule.
static BOOL CALLBACK list_window(HWND window, LPARAM arg) {
    struct panel_list_collect* c = (struct panel_list_collect*)arg;
    DWORD pid = 0;
    if (c == NULL || c->items == NULL || c->count >= c->cap) return TRUE;
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() || !IsWindowVisible(window) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
    struct panel_window_item* item = &c->items[c->count];
    int len = GetWindowTextW(window, item->title, ARRAYSIZE(item->title));
    if (len) {
        item->hwnd = window;
        panel_window_app_name(window, item->app, ARRAYSIZE(item->app));
        RECT rect;
        if (GetWindowRect(window, &rect)) {
            item->pos.x = rect.left;
            item->pos.y = rect.top;
        }
        else {
            item->pos.x = 0;
            item->pos.y = 0;
        }
        c->count++;
    }
    return TRUE;
}

static HWND selected_window(HWND dlg) {
    HWND list = GetDlgItem(dlg, IDC_WINDOWS);
    LRESULT idx = SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (idx == LB_ERR) return NULL;
    return (HWND)SendMessageW(list, LB_GETITEMDATA, (WPARAM)idx, 0);
}

static void ensure_valid_panel_focus(HWND dlg) {
    HWND focus = GetFocus();
    if (!focus || !IsChild(dlg, focus) ||
        !IsWindowVisible(focus) || !IsWindowEnabled(focus)) {
        HWND first = GetDlgItem(dlg, IDC_REFRESH);
        if (first) PostMessageW(dlg, WM_NEXTDLGCTL, (WPARAM)first, TRUE);
    }
}

static void update_apply_state(HWND dlg, struct context* ctx) {
    HWND list = GetDlgItem(dlg, IDC_WINDOWS);
    HWND apply = GetDlgItem(dlg, IDC_APPLY_CHANGE);
    int count = (int)SendMessageW(list, LB_GETCOUNT, 0, 0);
    HWND selected = selected_window(dlg);
    bool stale = false;

    if (selected != NULL && !IsWindow(selected)) {
        SendMessageW(list, LB_SETCURSEL, (WPARAM)-1, 0);
        selected = NULL;
        stale = true;
        g_stale_selection_hint = true;
    }
    if (ctx != NULL) notify_set_selection(ctx, selected);
    int protected_count = ctx != NULL ? guard_target_count(ctx) : 0;

    if (count <= 0) {
        if (protected_count > 0) {
            wchar_t hint[256];
            StringCchPrintfW(hint, ARRAYSIZE(hint),
                L"当前正在保护 %d 个窗口；暂无可选窗口。打开窗口后，请刷新列表。",
                protected_count);
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, hint);
        }
        else {
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, L"暂无可选窗口。打开窗口后，请刷新列表。");
        }
        EnableWindow(apply, FALSE);
        SetWindowTextW(apply, L"应用");
        InvalidateRect(apply, NULL, TRUE);
        if (stale) ensure_valid_panel_focus(dlg);
        return;
    }
    if (selected == NULL) {
        wchar_t hint[256];
        if (stale || g_stale_selection_hint) {
            StringCchCopyW(hint, ARRAYSIZE(hint), PANEL_STALE_HINT);
        }
        else if (protected_count > 0) {
            StringCchPrintfW(hint, ARRAYSIZE(hint),
                L"当前正在保护 %d 个窗口。选择一个窗口后点击“应用”可继续加入。",
                protected_count);
        }
        else {
            StringCchCopyW(hint, ARRAYSIZE(hint), PANEL_HINT_SELECT);
        }
        SetDlgItemTextW(dlg, IDC_SCOPE_HINT, hint);
        EnableWindow(apply, FALSE);
        SetWindowTextW(apply, L"应用");
        InvalidateRect(apply, NULL, TRUE);
        if (stale) ensure_valid_panel_focus(dlg);
        return;
    }
    g_stale_selection_hint = false;
    EnableWindow(apply, TRUE);
    struct notify_view view;
    notify_get_view(ctx, selected, &view);
    if (view.selected_is_effective || view.selected_is_pending) {
        if (view.stop_failed) {
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, L"停止失败，请重试；当前仍在保护此窗口。");
        }
        else if (view.stop_pending) {
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, L"正在停止保护，请稍候…");
        }
        else if (view.selected_is_effective) {
            if (protected_count > 1) {
                wchar_t hint[256];
                StringCchPrintfW(hint, ARRAYSIZE(hint),
                    L"正在保护此窗口；再次点击可取消。当前共保护 %d 个窗口。",
                    protected_count);
                SetDlgItemTextW(dlg, IDC_SCOPE_HINT, hint);
            }
            else {
                SetDlgItemTextW(dlg, IDC_SCOPE_HINT, L"正在保护此窗口；再次点击可取消。");
            }
        }
        else {
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, L"正在应用保护，请稍候；再次点击可取消。");
        }
        SetWindowTextW(apply, L"取消保护");
    }
    else if (view.selected_failed) {
        SetDlgItemTextW(dlg, IDC_SCOPE_HINT, view.failure_detail);
        SetWindowTextW(apply, L"应用");
    }
    else {
        if (protected_count > 0) {
            wchar_t hint[256];
            StringCchPrintfW(hint, ARRAYSIZE(hint),
                L"点击“应用”保护此窗口；当前已保护 %d 个窗口。", protected_count);
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, hint);
        }
        else {
            SetDlgItemTextW(dlg, IDC_SCOPE_HINT, PANEL_HINT_SELECTED);
        }
        SetWindowTextW(apply, L"应用");
    }
    InvalidateRect(apply, NULL, TRUE);
}

static void refresh_list(HWND dlg, struct context* ctx) {
    HWND list = GetDlgItem(dlg, IDC_WINDOWS);
    g_stale_selection_hint = false;
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, 0, 0);
    struct panel_list_collect c;
    ZeroMemory(&c, sizeof(c));
    c.cap = PANEL_MAX_LIST_WINDOWS;
    c.items = (struct panel_window_item*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                   sizeof(*c.items) * (size_t)c.cap);
    if (c.items != NULL) {
        EnumWindows(list_window, (LPARAM)&c);
        for (int i = 0; i < c.count; i++) {
            const struct panel_window_item* item = &c.items[i];
            int title_count = 0;
            for (int j = 0; j < c.count; j++) {
                if (wcscmp(c.items[j].title, item->title) == 0) title_count++;
            }
            wchar_t label[1024];
            if (title_count <= 1) {
                StringCchCopyW(label, ARRAYSIZE(label), item->title);
            }
            else {
                wchar_t base[256];
                panel_window_base(item, base, ARRAYSIZE(base));
                int base_count = 0;
                for (int j = 0; j < c.count; j++) {
                    if (wcscmp(c.items[j].title, item->title) != 0) continue;
                    wchar_t other[256];
                    panel_window_base(&c.items[j], other, ARRAYSIZE(other));
                    if (wcscmp(other, base) == 0) base_count++;
                }
                if (base_count > 1) {
                    StringCchPrintfW(label, ARRAYSIZE(label), L"%ls · 列表 #%d %ls",
                                     base, i + 1, item->title);
                }
                else {
                    StringCchPrintfW(label, ARRAYSIZE(label), L"%ls %ls", base, item->title);
                }
            }
            LRESULT idx = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)label);
            if (idx >= 0) {
                /* 只在本机列表项数据里保存 HWND；不持久化、不写日志/遥测。 */
                SendMessageW(list, LB_SETITEMDATA, (WPARAM)idx, (LPARAM)item->hwnd);
                HDC dc = GetDC(list);
                if (!dc) continue;
                HFONT old = SelectObject(dc, (HFONT)SendMessageW(list, WM_GETFONT, 0, 0));
                SIZE size;
                if (GetTextExtentPoint32W(dc, label, (int)wcslen(label), &size) &&
                    size.cx + 12 > SendMessageW(list, LB_GETHORIZONTALEXTENT, 0, 0))
                    SendMessageW(list, LB_SETHORIZONTALEXTENT, size.cx + 12, 0);
                SelectObject(dc, old);
                ReleaseDC(list, dc);
            }
        }
        HeapFree(GetProcessHeap(), 0, c.items);
    }
    update_apply_state(dlg, ctx);
}

static void draw_button(const DRAWITEMSTRUCT* item) {
    HDC dc = item->hDC;
    RECT r = item->rcItem;
    bool disabled = (item->itemState & ODS_DISABLED) != 0;
    bool primary = item->CtlID == IDC_REFRESH;
    int saved = SaveDC(dc);
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, disabled ? RGB(235,238,243) :
        (item->itemState & ODS_SELECTED) ? RGB(29,73,173) :
        primary ? RGB(35,94,210) : RGB(233,241,255));
    int radius = (r.bottom - r.top) / 2;
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, disabled ? RGB(98,109,126) :
        (primary || (item->itemState & ODS_SELECTED)) ? RGB(255,255,255) : RGB(28,77,169));
    wchar_t text[64];
    GetWindowTextW(item->hwndItem, text, ARRAYSIZE(text));
    DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (item->itemState & ODS_FOCUS) {
        InflateRect(&r, -4, -4);
        DrawFocusRect(dc, &r);
    }
    RestoreDC(dc, saved);
}

INT_PTR CALLBACK dlg_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    struct context* ctx = (struct context*)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
    case WM_INITDIALOG: {
        ctx = (struct context*)lp;
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        ctx->panel_ctx.pending_ico = LoadIconW(ctx->instance, MAKEINTRESOURCEW(IDI_ICON_PENDING));
        SendMessageW(dlg, WM_SETICON, ICON_SMALL, (LPARAM)ctx->panel_ctx.pending_ico);
        LOGFONTW font;
        if (GetObjectW((HFONT)SendMessageW(dlg, WM_GETFONT, 0, 0), sizeof(font), &font)) {
            font.lfHeight = font.lfHeight * 3 / 2;
            font.lfWeight = FW_BOLD;
            HFONT heading = CreateFontIndirectW(&font);
            if (heading) SendDlgItemMessageW(dlg, IDC_TITLE, WM_SETFONT, (WPARAM)heading, FALSE);
        }
        EnableWindow(GetDlgItem(dlg, IDC_APPLY_CHANGE), FALSE);
        SetWindowTextW(GetDlgItem(dlg, IDC_APPLY_CHANGE), L"应用");
        return TRUE;
    }
    case WM_SHOWWINDOW:
        if (wp && ctx) {
            refresh_list(dlg, ctx);
            if (ctx->show_pause_notice) {
                SetDlgItemTextW(dlg, IDC_MIGRATION, L"旧规则已暂停，其他设置已保留。");
                WritePrivateProfileStringW(L"Guard", L"PauseNoticeSeen", L"1", ctx->preferences_path);
                ctx->show_pause_notice = false;
            }
            notify_refresh_status(ctx);
            ensure_valid_panel_focus(dlg);
        }
        return FALSE;
    case WM_CTLCOLORDLG:
        return (INT_PTR)GetStockObject(WHITE_BRUSH);
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, GetDlgCtrlID((HWND)lp) == IDC_SCOPE_HINT
            ? RGB(28,77,169) : RGB(37,49,70));
        return (INT_PTR)GetStockObject(WHITE_BRUSH);
    case WM_DRAWITEM:
        draw_button((const DRAWITEMSTRUCT*)lp);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_WINDOWS:
            if (HIWORD(wp) == LBN_SELCHANGE) {
                g_stale_selection_hint = false;
                update_apply_state(dlg, ctx);
                if (ctx != NULL) notify_refresh_status(ctx);
            }
            return TRUE;
        case IDC_REFRESH:
            refresh_list(dlg, ctx);
            if (ctx != NULL) notify_refresh_status(ctx);
            return TRUE;
        case IDC_SETTINGS:
            DialogBoxParamW(ctx->instance, MAKEINTRESOURCEW(IDD_PREFERENCES), dlg, preferences, (LPARAM)ctx);
            return TRUE;
        case IDC_CHECK_UPDATE:
            SendMessageW(ctx->window_hwnd, WM_COMMAND, ID_CHECK_UPDATE_NOW, 0);
            return TRUE;
        case IDC_APPLY_CHANGE: {
            if (ctx == NULL) return TRUE;
            HWND selected = selected_window(dlg);
            if (selected == NULL) return TRUE;
            if (!IsWindow(selected)) {
                update_apply_state(dlg, ctx);
                notify_refresh_status(ctx);
                return TRUE;
            }
            struct notify_view view;
            notify_get_view(ctx, selected, &view);
            if (view.selected_is_effective || view.selected_is_pending) {
                bool ok = guard_disarm_window(ctx, selected);
                if (!ok) {
                    notify_operation_stop_failed(ctx, L"无法停止保护，请重试。");
                }
                else if (guard_is_target_armed(ctx, selected)) {
                    notify_operation_stopping(ctx, selected);
                }
                else if (!guard_is_armed(ctx)) {
                    notify_operation_stopped(ctx);
                }
                notify_refresh_status(ctx);
                update_apply_state(dlg, ctx);
                return TRUE;
            }
            notify_operation_begin(ctx, selected);
            if (!guard_arm_window(ctx, selected)) {
                notify_operation_failed(ctx, selected, PANEL_ARM_FAIL_HINT);
                notify_refresh_status(ctx);
                update_apply_state(dlg, ctx);
                return TRUE;
            }
            notify_refresh_status(ctx);
            update_apply_state(dlg, ctx);
            return TRUE;
        }
        case IDOK:
            return TRUE;
        case IDCANCEL:
            ShowWindow(dlg, SW_HIDE);
            return TRUE;
        }
        break;
    case WM_JYB_PANEL_UPDATE:
        if (ctx != NULL) update_apply_state(dlg, ctx);
        return TRUE;
        break;
    case WM_CLOSE:
        ShowWindow(dlg, SW_HIDE);
        return TRUE;
    case WM_DESTROY: {
        g_stale_selection_hint = false;
        HFONT heading = (HFONT)SendDlgItemMessageW(dlg, IDC_TITLE, WM_GETFONT, 0, 0);
        if (heading && heading != (HFONT)SendMessageW(dlg, WM_GETFONT, 0, 0)) DeleteObject(heading);
        break;
    }
    }
    return FALSE;
}
