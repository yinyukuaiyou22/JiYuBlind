// notify.c —— 托盘气泡 + 状态文本（只做非阻塞提示，不弹模态框）
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "notify.h"
#include "guard.h"
#include "telemetry.h"
#include <strsafe.h>

struct balloon_req {
    wchar_t title[80];
    wchar_t text[320];
    DWORD flags;
};

static CRITICAL_SECTION g_notify_lock;
static bool g_notify_ready = false;
static HWND g_notify_hwnd = NULL;
static wchar_t g_update_text[200];
static wchar_t g_diag_text[200];
static wchar_t g_notice_text[240];
static DWORD g_last_balloon_tick = 0;
static wchar_t g_last_balloon_text[200];
static int g_balloon_initialized = 0;

void notify_init(struct context* ctx) {
    if (!g_notify_ready) {
        InitializeCriticalSection(&g_notify_lock);
        g_notify_ready = true;
        g_update_text[0] = L'\0';
        g_diag_text[0] = L'\0';
        g_notice_text[0] = L'\0';
    }
    g_notify_hwnd = ctx != NULL ? ctx->window_hwnd : NULL;
}

void notify_shutdown(void) {
    g_notify_hwnd = NULL;
    if (g_notify_ready) {
        DeleteCriticalSection(&g_notify_lock);
        g_notify_ready = false;
    }
}

static void copy_text_locked(wchar_t* dst, size_t cap, const wchar_t* src) {
    if (!g_notify_ready) return;
    EnterCriticalSection(&g_notify_lock);
    if (src == NULL) dst[0] = L'\0';
    else StringCchCopyW(dst, cap, src);
    LeaveCriticalSection(&g_notify_lock);
}

void notify_set_update_text(const wchar_t* text) {
    if (!g_notify_ready) return;
    EnterCriticalSection(&g_notify_lock);
    if (text == NULL) g_update_text[0] = L'\0';
    else StringCchCopyW(g_update_text, sizeof(g_update_text) / sizeof(g_update_text[0]), text);
    HWND hwnd = g_notify_hwnd;
    LeaveCriticalSection(&g_notify_lock);
    if (hwnd != NULL) PostMessageW(hwnd, WM_JYB_STATUS, 0, 0);
}

void notify_set_diag_text(const wchar_t* text) {
    if (!g_notify_ready) return;
    EnterCriticalSection(&g_notify_lock);
    if (text == NULL) g_diag_text[0] = L'\0';
    else StringCchCopyW(g_diag_text, sizeof(g_diag_text) / sizeof(g_diag_text[0]), text);
    HWND hwnd = g_notify_hwnd;
    LeaveCriticalSection(&g_notify_lock);
    if (hwnd != NULL) PostMessageW(hwnd, WM_JYB_STATUS, 0, 0);
}

void notify_set_notice_text(const wchar_t* text) {
    if (!g_notify_ready) return;
    EnterCriticalSection(&g_notify_lock);
    if (text == NULL) g_notice_text[0] = L'\0';
    else StringCchCopyW(g_notice_text, sizeof(g_notice_text) / sizeof(g_notice_text[0]), text);
    HWND hwnd = g_notify_hwnd;
    LeaveCriticalSection(&g_notify_lock);
    if (hwnd != NULL) PostMessageW(hwnd, WM_JYB_STATUS, 0, 0);
}

void notify_refresh_status(struct context* ctx) {
    if (ctx == NULL) return;
    if (ctx->window_hwnd != NULL &&
        GetWindowThreadProcessId(ctx->window_hwnd, NULL) != GetCurrentThreadId()) {
        PostMessageW(ctx->window_hwnd, WM_JYB_STATUS, 0, 0);
        return;
    }
    struct guard_status_snapshot st;
    ZeroMemory(&st, sizeof(st));
    guard_get_status(ctx, &st);

    wchar_t guard_line[256];
    wchar_t update_text[200];
    wchar_t diag_text[200];
    wchar_t notice_text[240];
    wchar_t panel_text[1024];
    wchar_t tip[128];

    if (!ctx->guard.armed) {
        StringCchPrintfW(guard_line, sizeof(guard_line) / sizeof(guard_line[0]),
                         L"状态：未开启保护（请选择窗口并点击“应用”）");
    }
    else if (st.fail > 0) {
        if (st.degraded_err == 8 && st.fail_img[0] != L'\0') {
            StringCchPrintfW(guard_line, sizeof(guard_line) / sizeof(guard_line[0]),
                             L"状态：保护中，%d 个进程，%d 正常，%d 异常（分层窗口错误 8：%ls）",
                             st.active, st.ok, st.fail, st.fail_img);
        }
        else {
            StringCchPrintfW(guard_line, sizeof(guard_line) / sizeof(guard_line[0]),
                             L"状态：保护中，%d 个进程，%d 正常，%d 异常（错误码 %lu）",
                             st.active, st.ok, st.fail, (unsigned long)st.degraded_err);
        }
    }
    else if (st.active == 0) {
        StringCchPrintfW(guard_line, sizeof(guard_line) / sizeof(guard_line[0]),
                         L"状态：保护已开启，等待目标窗口出现");
    }
    else {
        StringCchPrintfW(guard_line, sizeof(guard_line) / sizeof(guard_line[0]),
                         L"状态：保护中，%d 个进程正常", st.ok);
    }

    update_text[0] = L'\0';
    diag_text[0] = L'\0';
    notice_text[0] = L'\0';
    if (g_notify_ready) {
        EnterCriticalSection(&g_notify_lock);
        StringCchCopyW(update_text, sizeof(update_text) / sizeof(update_text[0]), g_update_text);
        StringCchCopyW(diag_text, sizeof(diag_text) / sizeof(diag_text[0]), g_diag_text);
        StringCchCopyW(notice_text, sizeof(notice_text) / sizeof(notice_text[0]), g_notice_text);
        LeaveCriticalSection(&g_notify_lock);
    }

    StringCchCopyW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), guard_line);
    if (notice_text[0] != L'\0') {
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n公告：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), notice_text);
    }
    if (update_text[0] != L'\0') {
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n更新：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), update_text);
    }
    if (diag_text[0] != L'\0') {
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n诊断包：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), diag_text);
    }

    if (ctx->panel_ctx.panel_hwnd != NULL && IsWindow(ctx->panel_ctx.panel_hwnd)) {
        SetDlgItemTextW(ctx->panel_ctx.panel_hwnd, IDC_PROTECT_STATUS, panel_text);
    }

    /* 托盘 tooltip：尽量短，只显示核心保护状态 */
    if (!ctx->guard.armed) {
        StringCchCopyW(tip, sizeof(tip) / sizeof(tip[0]), L"JiYuBlind - 未开启保护");
    }
    else if (st.fail > 0) {
        StringCchPrintfW(tip, sizeof(tip) / sizeof(tip[0]), L"JiYuBlind - 保护中（%d 异常）", st.fail);
    }
    else if (st.active == 0) {
        StringCchCopyW(tip, sizeof(tip) / sizeof(tip[0]), L"JiYuBlind - 保护已开启，等待窗口");
    }
    else {
        StringCchCopyW(tip, sizeof(tip) / sizeof(tip[0]), L"JiYuBlind - 保护中");
    }

    if (ctx->window_hwnd != NULL) {
        NOTIFYICONDATAW nid;
        ZeroMemory(&nid, sizeof(nid));
        nid.cbSize = sizeof(NOTIFYICONDATAW);
        nid.hWnd = ctx->window_hwnd;
        nid.uID = 1001;
        nid.uFlags = NIF_TIP | NIF_ICON;
        if (ctx->panel_ctx.pending_ico != NULL) {
            nid.hIcon = (ctx->guard.armed && st.fail == 0) ? ctx->panel_ctx.using_ico : ctx->panel_ctx.pending_ico;
            if (nid.hIcon == NULL) nid.hIcon = ctx->tray_nid.hIcon;
        }
        else {
            nid.hIcon = ctx->tray_nid.hIcon;
        }
        StringCchCopyW(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), tip);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void notify_refresh_status_async(struct context* ctx) {
    if (ctx == NULL || ctx->window_hwnd == NULL) {
        if (ctx != NULL) notify_refresh_status(ctx);
        return;
    }
    PostMessageW(ctx->window_hwnd, WM_JYB_STATUS, 0, 0);
}

void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    if (ctx == NULL || ctx->window_hwnd == NULL || text == NULL || text[0] == L'\0') return;
    DWORD now = GetTickCount();
    /* 同一内容 60 秒内不重复弹，避免动画/错误风暴刷屏 */
    if (g_balloon_initialized && g_last_balloon_text[0] != L'\0' &&
        wcscmp(g_last_balloon_text, text) == 0 &&
        (DWORD)(now - g_last_balloon_tick) < 60000) {
        return;
    }
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = ctx->window_hwnd;
    nid.uID = 1001;
    nid.uFlags = NIF_INFO;
    StringCchCopyW(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(nid.szInfoTitle[0]),
                   title != NULL ? title : L"JiYuBlind");
    StringCchCopyW(nid.szInfo, sizeof(nid.szInfo) / sizeof(nid.szInfo[0]), text);
    nid.dwInfoFlags = flags != 0 ? flags : NIIF_INFO;
    nid.uTimeout = 8000;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    g_last_balloon_tick = now;
    StringCchCopyW(g_last_balloon_text, sizeof(g_last_balloon_text) / sizeof(g_last_balloon_text[0]), text);
    g_balloon_initialized = 1;
}

void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    if (ctx == NULL || ctx->window_hwnd == NULL || text == NULL || text[0] == L'\0') return;
    struct balloon_req* req = (struct balloon_req*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*req));
    if (req == NULL) return;
    StringCchCopyW(req->title, sizeof(req->title) / sizeof(req->title[0]),
                   title != NULL ? title : L"JiYuBlind");
    StringCchCopyW(req->text, sizeof(req->text) / sizeof(req->text[0]), text);
    req->flags = flags;
    if (!PostMessageW(ctx->window_hwnd, WM_JYB_NOTIFY, 0, (LPARAM)req)) {
        HeapFree(GetProcessHeap(), 0, req);
    }
}

void notify_handle_message(struct context* ctx, UINT msg, WPARAM wparam, LPARAM lparam) {
    (void)wparam;
    if (msg == WM_JYB_NOTIFY) {
        struct balloon_req* req = (struct balloon_req*)lparam;
        if (req != NULL) {
            notify_balloon_now(ctx, req->title, req->text, req->flags);
            HeapFree(GetProcessHeap(), 0, req);
        }
    }
    else if (msg == WM_JYB_STATUS) {
        notify_refresh_status(ctx);
    }
}
