#include "lilith_is_all_you_need.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"

#define PANEL_MAX_LIST_WINDOWS 512
#define PANEL_STALE_HINT L"所选窗口已关闭，请刷新列表"
#define PANEL_ARM_FAIL_HINT L"无法保护所选窗口；请刷新列表后重试。"
/* 1.2.4：面板固定两行。第一行只说“当前选中窗口的结果”，第二行只说“名单汇总或下一步”，
   详情（窗口模式、失败原因、公告、更新、诊断）留在下方详情区，由 notify.c 单独写入。 */
#define PANEL_LINE_NO_SELECTION L"尚未选择窗口"
#define PANEL_LINE_NO_WINDOW L"暂无可选窗口"
#define PANEL_LINE_NOT_APPLIED L"此窗口尚未应用"
#define PANEL_LINE_APPLYING L"正在应用，请稍候"
#define PANEL_LINE_APPLIED L"此窗口已应用"
#define PANEL_LINE_FAILED L"此窗口应用失败，请重试"
#define PANEL_LINE_STOPPING L"正在停止，请稍候"
#define PANEL_LINE_STOPPED L"已停止"
#define PANEL_LINE_STOP_FAILED L"停止失败，请重试停止"
#define PANEL_LINE_SCOPE_UNCERTAIN L"当前窗口状态待确认"
#define PANEL_LINE_SCOPE_UNJOINED L"全屏窗口尚未加入保护"
#define PANEL_LINE_SCOPE_CLOSED L"原窗口已关闭，请核对全屏"
#define PANEL_LINE_SCOPE_NO_WINDOWS L"已无保护窗口"
#define PANEL_NEXT_SELECT L"选择窗口后点击应用"
#define PANEL_NEXT_APPLY L"点击“应用”保护此窗口"
#define PANEL_NEXT_RETRY L"点击“应用”重试"
#define PANEL_NEXT_RETRY_STOP L"点击“取消保护”重试停止"
#define PANEL_NEXT_RETRY_STOP_TRAY L"请在托盘菜单选择“停止保护”重试"
#define PANEL_NEXT_WAIT L"请稍候"
#define PANEL_NEXT_REFRESH L"打开窗口后，请刷新列表"
#define PANEL_GUIDE_UNCERTAIN L"请刷新列表并核对"
#define PANEL_GUIDE_UNJOINED L"请刷新列表并手动加入"
#define PANEL_GUIDE_CLOSED L"请刷新列表并核对全屏窗口"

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

/* 范围异常只在面板第一行给一次主展示位置，详情区不再重复（notify.c 侧同步收敛）。 */
static void panel_scope_texts(int kind, const wchar_t** line, const wchar_t** guide) {
    *line = NULL;
    *guide = NULL;
    switch (kind) {
    case GUARD_SCOPE_UNJOINED_FULLSCREEN:
        *line = PANEL_LINE_SCOPE_UNJOINED;
        *guide = PANEL_GUIDE_UNJOINED;
        break;
    case GUARD_SCOPE_ORIGINAL_CLOSED:
        *line = PANEL_LINE_SCOPE_CLOSED;
        *guide = PANEL_GUIDE_CLOSED;
        break;
    case GUARD_SCOPE_UNCERTAIN:
        *line = PANEL_LINE_SCOPE_UNCERTAIN;
        *guide = PANEL_GUIDE_UNCERTAIN;
        break;
    case GUARD_SCOPE_NO_WINDOWS:
        /* 最后一个名单窗口意外消失：明确说明已无保护窗口，下一步就是重新选择并应用。 */
        *line = PANEL_LINE_SCOPE_NO_WINDOWS;
        *guide = PANEL_NEXT_SELECT;
        break;
    default:
        break;
    }
}

/* 只统计工具确认成功的窗口；处理中与失败单独说明，不混入成功数。 */
static void panel_compact_counts(const struct guard_status_snapshot* st, wchar_t* out, size_t cap) {
    wchar_t parts[3][32];
    int n = 0;
    out[0] = L'\0';
    if (st == NULL || cap == 0) return;
    if (st->ok > 0) StringCchPrintfW(parts[n++], ARRAYSIZE(parts[0]), L"已应用 %d 个", st->ok);
    if (st->pending > 0) StringCchPrintfW(parts[n++], ARRAYSIZE(parts[0]), L"处理中 %d 个", st->pending);
    if (st->fail > 0) StringCchPrintfW(parts[n++], ARRAYSIZE(parts[0]), L"失败 %d 个", st->fail);
    for (int i = 0; i < n; i++) {
        if (i > 0) StringCchCatW(out, cap, L"，");
        StringCchCatW(out, cap, parts[i]);
    }
}

static void panel_summary_text(const struct guard_status_snapshot* st, wchar_t* out, size_t cap) {
    wchar_t counts[96];
    int total;
    if (out == NULL || cap == 0) return;
    out[0] = L'\0';
    if (st == NULL) return;
    total = st->ok + st->pending + st->fail;
    if (total <= 0) return;
    if (st->ok == total) {
        StringCchPrintfW(out, cap, L"共 %d 个窗口，已应用 %d 个", total, st->ok);
        return;
    }
    panel_compact_counts(st, counts, ARRAYSIZE(counts));
    if (st->ok > 0) StringCchCopyW(out, cap, counts);
    else StringCchPrintfW(out, cap, L"共 %d 个窗口，%ls", total, counts);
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

    struct guard_status_snapshot st;
    ZeroMemory(&st, sizeof(st));
    if (ctx != NULL) guard_get_status(ctx, &st);
    struct guard_scope_snapshot scope;
    ZeroMemory(&scope, sizeof(scope));
    if (ctx != NULL) guard_get_scope_status(ctx, &scope);
    struct notify_view view;
    ZeroMemory(&view, sizeof(view));
    if (ctx != NULL) notify_get_view(ctx, selected, &view);

    const wchar_t* scope_line = NULL;
    const wchar_t* scope_guide = NULL;
    panel_scope_texts(scope.kind, &scope_line, &scope_guide);

    wchar_t line1[128];
    wchar_t line2[192];
    wchar_t summary[128];
    line1[0] = L'\0';
    line2[0] = L'\0';
    panel_summary_text(&st, summary, ARRAYSIZE(summary));

    bool cancel = false;
    if (scope_line != NULL) {
        /* 范围异常优先占据第一行：此时保护范围不可信，先引导核对，名单汇总仍保留在第二行。 */
        StringCchCopyW(line1, ARRAYSIZE(line1), scope_line);
        if (summary[0] != L'\0') {
            StringCchPrintfW(line2, ARRAYSIZE(line2), L"%ls · %ls", scope_guide, summary);
        }
        else {
            StringCchCopyW(line2, ARRAYSIZE(line2), scope_guide);
        }
    }
    else if (count <= 0) {
        StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_NO_WINDOW);
        if (summary[0] != L'\0') StringCchCopyW(line2, ARRAYSIZE(line2), summary);
        else StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_NEXT_REFRESH);
    }
    else if (selected == NULL) {
        StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_NO_SELECTION);
        if (stale || g_stale_selection_hint) StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_STALE_HINT);
        else if (summary[0] != L'\0') StringCchCopyW(line2, ARRAYSIZE(line2), summary);
        else StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_NEXT_SELECT);
    }
    else {
        g_stale_selection_hint = false;
        /* 第一行只描述当前选中窗口的最近一次结果，不借用其他窗口的成功。 */
        if (view.stop_failed) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_STOP_FAILED);
            cancel = view.selected_is_effective || view.selected_is_pending;
        }
        else if (view.stop_pending) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_STOPPING);
            cancel = true;
        }
        else if (view.selected_is_effective) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_APPLIED);
            cancel = true;
        }
        else if (view.selected_is_pending) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_APPLYING);
            cancel = true;
        }
        else if (view.selected_failed) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_FAILED);
        }
        else if (view.state == NOTIFY_VIEW_STOPPED) {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_STOPPED);
        }
        else {
            StringCchCopyW(line1, ARRAYSIZE(line1), PANEL_LINE_NOT_APPLIED);
        }

        if (summary[0] != L'\0') {
            StringCchCopyW(line2, ARRAYSIZE(line2), summary);
        }
        else if (view.stop_failed) {
            /* 当前选中行可执行停止/取消时指引面板按钮；否则全局停止失败只能走托盘
               “停止保护”，不能让第二行指引一个文字为“应用”的按钮去重试停止。 */
            StringCchCopyW(line2, ARRAYSIZE(line2),
                           cancel ? PANEL_NEXT_RETRY_STOP : PANEL_NEXT_RETRY_STOP_TRAY);
        }
        else if (view.stop_pending || view.selected_is_pending) {
            StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_NEXT_WAIT);
        }
        else if (view.selected_failed) {
            StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_NEXT_RETRY);
        }
        else {
            StringCchCopyW(line2, ARRAYSIZE(line2), PANEL_NEXT_APPLY);
        }
    }

    SetDlgItemTextW(dlg, IDC_SCOPE_HINT, line1);
    SetDlgItemTextW(dlg, IDC_SUMMARY_HINT, line2);
    bool apply_enabled = selected != NULL && count > 0;
    EnableWindow(apply, apply_enabled);
    /* 禁用（无选择/空列表）时按钮必须保持“应用”口径，避免出现不可点击的“取消保护”。 */
    SetWindowTextW(apply, (cancel && apply_enabled) ? L"取消保护" : L"应用");
    InvalidateRect(apply, NULL, TRUE);
    if (stale) ensure_valid_panel_focus(dlg);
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
        /* 暂停提示只在需要时出现，避免长期占用核心区域。 */
        ShowWindow(GetDlgItem(dlg, IDC_MIGRATION), SW_HIDE);
        return TRUE;
    }
    case WM_SHOWWINDOW:
        if (wp && ctx) {
            refresh_list(dlg, ctx);
            if (ctx->show_pause_notice) {
                SetDlgItemTextW(dlg, IDC_MIGRATION, L"旧规则已暂停，其他设置已保留。");
                ShowWindow(GetDlgItem(dlg, IDC_MIGRATION), SW_SHOW);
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
