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

enum notify_operation_state {
    NOTIFY_OP_NOT_STARTED = 0,
    NOTIFY_OP_APPLYING,
    NOTIFY_OP_SUCCESS,
    NOTIFY_OP_FAILED,
    NOTIFY_OP_STOPPED
};

static int g_op_state = NOTIFY_OP_NOT_STARTED;
static bool g_ever_armed = false;
static bool g_stopped = false;
static HWND g_selected_hwnd = NULL;
static HWND g_attempt_hwnd = NULL;

/* 最近一次显式失败（例如 guard_arm_window 同步拒绝）。它与 guard 当前
   有效状态分开保存，切换列表选择只改变“当前所选”，不会清除或改写它。 */
static bool g_last_attempt_failed = false;
static HWND g_last_failed_hwnd = NULL;
static wchar_t g_last_failure_detail[200];

/* 停止请求的确认状态：只有 guard 确认未 armed 才算已停止。 */
static bool g_stop_pending = false;
static bool g_stop_failed = false;
static wchar_t g_stop_detail[200];
static bool g_prev_armed = false;

void notify_init(struct context* ctx) {
    g_op_state = NOTIFY_OP_NOT_STARTED;
    g_ever_armed = false;
    g_stopped = false;
    g_selected_hwnd = NULL;
    g_attempt_hwnd = NULL;
    g_last_attempt_failed = false;
    g_last_failed_hwnd = NULL;
    g_last_failure_detail[0] = L'\0';
    g_stop_pending = false;
    g_stop_failed = false;
    g_stop_detail[0] = L'\0';
    g_prev_armed = false;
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

void notify_set_selection(struct context* ctx, HWND selected_hwnd) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_selected_hwnd = selected_hwnd;
}

void notify_operation_begin(struct context* ctx, HWND target_hwnd) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_op_state = NOTIFY_OP_APPLYING;
    g_attempt_hwnd = target_hwnd;
    g_stopped = false;
    g_stop_pending = false;
    g_stop_failed = false;
    g_stop_detail[0] = L'\0';
    g_last_attempt_failed = false;
    g_last_failed_hwnd = NULL;
    g_last_failure_detail[0] = L'\0';
    g_prev_armed = false;
}

void notify_operation_failed(struct context* ctx, HWND target_hwnd, const wchar_t* detail) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_op_state = NOTIFY_OP_FAILED;
    g_attempt_hwnd = target_hwnd;
    g_last_attempt_failed = true;
    g_last_failed_hwnd = target_hwnd;
    g_stopped = false;
    g_stop_pending = false;
    g_stop_failed = false;
    g_stop_detail[0] = L'\0';
    if (detail == NULL) g_last_failure_detail[0] = L'\0';
    else StringCchCopyW(g_last_failure_detail, ARRAYSIZE(g_last_failure_detail), detail);
}

void notify_operation_stopped(struct context* ctx) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_op_state = NOTIFY_OP_STOPPED;
    g_ever_armed = true;
    g_stopped = true;
    g_attempt_hwnd = NULL;
    g_stop_pending = false;
    g_stop_failed = false;
    g_stop_detail[0] = L'\0';
    g_last_attempt_failed = false;
    g_last_failed_hwnd = NULL;
    g_last_failure_detail[0] = L'\0';
}

void notify_operation_stopping(struct context* ctx, HWND target_hwnd) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_stop_pending = true;
    g_stop_failed = false;
    g_stop_detail[0] = L'\0';
    if (target_hwnd != NULL) g_attempt_hwnd = target_hwnd;
}

void notify_operation_stop_failed(struct context* ctx, const wchar_t* detail) {
    (void)ctx;
    if (!g_notify_ready) return;
    g_stop_pending = false;
    g_stop_failed = true;
    if (detail == NULL || detail[0] == L'\0')
        StringCchCopyW(g_stop_detail, ARRAYSIZE(g_stop_detail), L"无法停止保护，请重试。");
    else
        StringCchCopyW(g_stop_detail, ARRAYSIZE(g_stop_detail), detail);
}

static void build_guard_failure_detail(const struct guard_status_snapshot* st,
                                       wchar_t* out, size_t cap) {
    if (st != NULL && st->fail > 0 && st->degraded_err == 8 && st->fail_img[0] != L'\0') {
        StringCchPrintfW(out, cap,
            L"无法保护所选窗口（分层窗口错误 8：%ls）；请确认窗口可捕获后重试或换选其他窗口。",
            st->fail_img);
    }
    else if (st != NULL && st->fail > 0 && st->degraded_err != 0) {
        StringCchPrintfW(out, cap,
            L"无法保护所选窗口（错误码 %lu）；请确认目标窗口仍在运行后重试或换选其他窗口。",
            (unsigned long)st->degraded_err);
    }
    else {
        StringCchCopyW(out, cap,
            L"无法保护所选窗口；请确认目标窗口仍在运行后重试或换选其他窗口。");
    }
}

static const wchar_t* operation_relation_text(HWND target, HWND selected) {
    if (target != NULL && selected != NULL && target == selected)
        return L"当前所选窗口";
    if (selected != NULL) return L"列表中的另一窗口";
    return L"已应用的窗口";
}

static HWND notify_find_target(struct context* ctx, int mode) {
    int n = guard_target_count(ctx);
    for (int i = 0; i < n; i++) {
        HWND h = guard_hwnd_at(ctx, i);
        struct guard_status_snapshot s;
        if (h == NULL) continue;
        guard_get_target_status(ctx, h, &s);
        if (mode == 1 && s.ok > 0) return h;
        if (mode == 2 && s.fail > 0) return h;
        if (mode == 3 && s.pending > 0) return h;
    }
    return NULL;
}

/* 从 guard 现状与最近一次尝试共同生成唯一视图；不修改任何状态。 */
static void notify_compute_view(struct context* ctx, HWND selected, struct notify_view* out) {
    struct guard_status_snapshot st;
    struct guard_status_snapshot ts;
    bool armed;
    HWND target;
    bool selected_armed;
    bool sel_ok;
    bool sel_pending;
    bool sel_fail;
    bool effective;
    bool failed_now;
    bool pending;
    bool stopped;
    bool show_last_fail;
    HWND fail_hwnd = NULL;

    ZeroMemory(out, sizeof(*out));
    out->state = NOTIFY_VIEW_NOT_STARTED;
    ZeroMemory(&st, sizeof(st));
    ZeroMemory(&ts, sizeof(ts));
    if (ctx != NULL) guard_get_status(ctx, &st);
    armed = ctx != NULL && guard_is_armed(ctx);
    target = ctx != NULL ? guard_target_hwnd(ctx) : NULL;
    selected_armed = selected != NULL && ctx != NULL && guard_is_target_armed(ctx, selected);
    if (selected_armed) guard_get_target_status(ctx, selected, &ts);
    sel_ok = selected_armed && ts.ok > 0 && ts.fail == 0;
    sel_pending = selected_armed && ts.ok == 0 && ts.fail == 0;
    sel_fail = selected_armed && ts.fail > 0;

    effective = armed && target != NULL && st.ok > 0 && st.fail == 0 && st.pending == 0;
    failed_now = armed && st.fail > 0;
    pending = armed && !effective && !failed_now;
    stopped = !armed && !g_stop_failed && !g_last_attempt_failed &&
              (g_stopped || g_ever_armed || g_stop_pending);

    show_last_fail = g_last_attempt_failed || failed_now || sel_fail;
    if (stopped) show_last_fail = false;
    if (show_last_fail) {
        if (selected != NULL && selected_armed && sel_fail)
            fail_hwnd = selected;
        else if (g_last_attempt_failed && g_last_failed_hwnd != NULL)
            fail_hwnd = g_last_failed_hwnd;
        else if (failed_now)
            fail_hwnd = notify_find_target(ctx, 2);
        if (fail_hwnd == NULL && failed_now) fail_hwnd = target;
    }

    out->active_count = st.active;
    out->ok_count = st.ok;
    out->pending_count = st.pending;
    out->fail_count = st.fail;
    out->has_effective = armed && st.ok > 0;
    out->selected_is_effective = sel_ok;
    out->selected_is_pending = sel_pending;
    out->effective_hwnd = sel_ok ? selected
                        : (out->has_effective ? (notify_find_target(ctx, 1) != NULL
                                              ? notify_find_target(ctx, 1) : target)
                                              : NULL);
    out->pending_hwnd = sel_pending ? selected
                       : (pending ? (notify_find_target(ctx, 3) != NULL
                                    ? notify_find_target(ctx, 3) : target)
                                  : NULL);
    out->attempt_hwnd = g_attempt_hwnd;
    out->last_attempt_failed = show_last_fail;
    out->last_failure_hwnd = show_last_fail ? fail_hwnd : NULL;
    out->stop_pending = armed && g_stop_pending && !g_stop_failed;
    out->stop_failed = g_stop_failed;
    if (show_last_fail) {
        if (selected != NULL && selected_armed && sel_fail) {
            build_guard_failure_detail(&ts, out->failure_detail,
                                       ARRAYSIZE(out->failure_detail));
        }
        else if (g_last_attempt_failed && fail_hwnd == g_last_failed_hwnd &&
                 g_last_failure_detail[0] != L'\0') {
            StringCchCopyW(out->failure_detail, ARRAYSIZE(out->failure_detail),
                           g_last_failure_detail);
        }
        else if (failed_now) {
            if (fail_hwnd != NULL) {
                struct guard_status_snapshot fst;
                ZeroMemory(&fst, sizeof(fst));
                guard_get_target_status(ctx, fail_hwnd, &fst);
                build_guard_failure_detail(&fst, out->failure_detail,
                                           ARRAYSIZE(out->failure_detail));
            }
            else {
                build_guard_failure_detail(&st, out->failure_detail,
                                           ARRAYSIZE(out->failure_detail));
            }
        }
        else if (g_last_failure_detail[0] != L'\0') {
            StringCchCopyW(out->failure_detail, ARRAYSIZE(out->failure_detail),
                           g_last_failure_detail);
        }
        else {
            StringCchCopyW(out->failure_detail, ARRAYSIZE(out->failure_detail),
                           L"无法保护所选窗口；请刷新列表后重试。");
        }
    }
    if (g_stop_failed) {
        StringCchCopyW(out->stop_detail, ARRAYSIZE(out->stop_detail),
                       g_stop_detail[0] != L'\0' ? g_stop_detail : L"无法停止保护，请重试。");
    }
    else if (armed && g_stop_pending) {
        StringCchCopyW(out->stop_detail, ARRAYSIZE(out->stop_detail),
                       L"停止尚未确认，请稍候重试。");
    }
    out->selected_failed = selected != NULL &&
        ((selected_armed && sel_fail) || (show_last_fail && fail_hwnd == selected));

    if (g_stop_failed) {
        out->state = NOTIFY_VIEW_STOP_FAILED;
    }
    else if (armed && g_stop_pending) {
        out->state = NOTIFY_VIEW_STOPPING;
    }
    else if (stopped) {
        out->state = NOTIFY_VIEW_STOPPED;
    }
    else if (failed_now) {
        out->state = NOTIFY_VIEW_FAILED;
    }
    else if (effective) {
        if (show_last_fail && selected != NULL && fail_hwnd == selected)
            out->state = NOTIFY_VIEW_FAILED;
        else
            out->state = NOTIFY_VIEW_PROTECTED;
    }
    else if (pending) {
        if (show_last_fail && selected != NULL && fail_hwnd == selected)
            out->state = NOTIFY_VIEW_FAILED;
        else
            out->state = NOTIFY_VIEW_APPLYING;
    }
    else if (show_last_fail) {
        out->state = NOTIFY_VIEW_FAILED;
    }
    else {
        out->state = NOTIFY_VIEW_NOT_STARTED;
    }
}

void notify_get_view(struct context* ctx, HWND selected_hwnd, struct notify_view* out) {
    if (out == NULL) return;
    notify_compute_view(ctx, selected_hwnd, out);
}

const wchar_t* notify_operation_failure_for(struct context* ctx, HWND hwnd) {
    struct notify_view view;
    static wchar_t detail[200];
    if (hwnd == NULL) return NULL;
    notify_compute_view(ctx, hwnd, &view);
    if (!view.selected_failed) return NULL;
    StringCchCopyW(detail, ARRAYSIZE(detail), view.failure_detail);
    return detail;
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
    bool armed = guard_is_armed(ctx);
    HWND target = guard_target_hwnd(ctx);

    /* 归一化停止/停止失败状态：只有 guard 确认未 armed 才进入已停止。
       直接 disarm（如托盘命令或目标窗口消失）也通过 armed 下降沿确认。 */
    if (!armed) {
        if (g_prev_armed) {
            g_stopped = true;
            g_stop_pending = false;
            g_stop_failed = false;
            g_stop_detail[0] = L'\0';
        }
        if (g_stop_pending) {
            g_stop_pending = false;
            g_stopped = true;
        }
        if (g_stop_failed) {
            g_stop_failed = false;
            g_stop_detail[0] = L'\0';
        }
        if (g_stopped) {
            g_last_attempt_failed = false;
            g_last_failed_hwnd = NULL;
            g_last_failure_detail[0] = L'\0';
            g_attempt_hwnd = NULL;
        }
    }
    else {
        g_ever_armed = true;
        {
            bool failed_target_ok = false;
            if (g_last_attempt_failed && g_last_failed_hwnd != NULL) {
                struct guard_status_snapshot fst;
                ZeroMemory(&fst, sizeof(fst));
                guard_get_target_status(ctx, g_last_failed_hwnd, &fst);
                failed_target_ok = guard_is_target_armed(ctx, g_last_failed_hwnd) &&
                                   fst.active > 0 && fst.ok > 0 && fst.fail == 0;
            }
            if (failed_target_ok || (g_last_attempt_failed && target != NULL &&
                                     target == g_last_failed_hwnd && st.ok > 0 && st.fail == 0)) {
                g_last_attempt_failed = false;
                g_last_failed_hwnd = NULL;
                g_last_failure_detail[0] = L'\0';
            }
        }
        if (st.ok > 0 && st.fail == 0 && !g_last_attempt_failed) {
            g_stopped = false;
            g_attempt_hwnd = target;
        }
    }
    g_prev_armed = armed;

    struct notify_view view;
    notify_compute_view(ctx, g_selected_hwnd, &view);

    wchar_t guard_line[320];
    wchar_t secondary[320];
    wchar_t panel_text[1024];
    wchar_t tip[128];
    wchar_t update_text[200];
    wchar_t diag_text[200];
    wchar_t notice_text[240];
    guard_line[0] = L'\0';
    secondary[0] = L'\0';

    if (view.state == NOTIFY_VIEW_NOT_STARTED) {
        StringCchCopyW(guard_line, ARRAYSIZE(guard_line), L"当前操作：未开始");
    }
    else if (view.state == NOTIFY_VIEW_APPLYING) {
        HWND op_target = view.pending_hwnd != NULL ? view.pending_hwnd
                       : (view.attempt_hwnd != NULL ? view.attempt_hwnd : target);
        StringCchPrintfW(guard_line, ARRAYSIZE(guard_line),
                         L"当前操作：处理中（正在应用：%ls…）",
                         operation_relation_text(op_target, g_selected_hwnd));
    }
    else if (view.state == NOTIFY_VIEW_PROTECTED) {
        if (view.ok_count > 1) {
            StringCchPrintfW(guard_line, ARRAYSIZE(guard_line),
                             L"当前操作：成功（正在保护 %d 个窗口）",
                             view.ok_count);
        }
        else {
            StringCchPrintfW(guard_line, ARRAYSIZE(guard_line),
                             L"当前操作：成功（正在保护：%ls）",
                             operation_relation_text(view.effective_hwnd, g_selected_hwnd));
        }
    }
    else if (view.state == NOTIFY_VIEW_FAILED) {
        StringCchPrintfW(guard_line, ARRAYSIZE(guard_line),
                         L"当前操作：失败（%ls）", view.failure_detail);
        if (view.has_effective) {
            if (view.ok_count > 1) {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护 %d 个窗口",
                                 view.ok_count);
            }
            else {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护%ls",
                                 operation_relation_text(view.effective_hwnd, g_selected_hwnd));
            }
        }
    }
    else if (view.state == NOTIFY_VIEW_STOPPING) {
        StringCchCopyW(guard_line, ARRAYSIZE(guard_line),
                       L"当前操作：正在停止（停止尚未确认，请稍候重试。）");
        if (view.has_effective) {
            if (view.ok_count > 1) {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护 %d 个窗口",
                                 view.ok_count);
            }
            else {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护%ls",
                                 operation_relation_text(view.effective_hwnd, g_selected_hwnd));
            }
        }
    }
    else if (view.state == NOTIFY_VIEW_STOP_FAILED) {
        StringCchPrintfW(guard_line, ARRAYSIZE(guard_line),
                         L"当前操作：停止失败（%ls）", view.stop_detail);
        if (view.has_effective) {
            if (view.ok_count > 1) {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护 %d 个窗口",
                                 view.ok_count);
            }
            else {
                StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                                 L"当前有效保护：正在保护%ls",
                                 operation_relation_text(view.effective_hwnd, g_selected_hwnd));
            }
        }
    }
    else {
        StringCchCopyW(guard_line, ARRAYSIZE(guard_line), L"当前操作：已停止");
    }

    if (view.state == NOTIFY_VIEW_PROTECTED && view.last_attempt_failed) {
        StringCchPrintfW(secondary, ARRAYSIZE(secondary),
                         L"最近尝试：保护%ls失败（%ls）",
                         operation_relation_text(view.last_failure_hwnd, g_selected_hwnd),
                         view.failure_detail);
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
    if (secondary[0] != L'\0') {
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), secondary);
    }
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
        PostMessageW(ctx->panel_ctx.panel_hwnd, WM_JYB_PANEL_UPDATE, 0, 0);
    }

    /* 托盘 tooltip：尽量短，并明确区分当前选择与真实保护结果 */
    if (view.state == NOTIFY_VIEW_NOT_STARTED) {
        StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 未开始");
    }
    else if (view.state == NOTIFY_VIEW_APPLYING) {
        StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 正在应用保护");
    }
    else if (view.state == NOTIFY_VIEW_PROTECTED) {
        if (view.ok_count > 1)
            StringCchPrintfW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护成功（%d 个窗口）", view.ok_count);
        else if (g_selected_hwnd != NULL && view.effective_hwnd == g_selected_hwnd)
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护成功（所选窗口）");
        else if (g_selected_hwnd != NULL)
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护成功（另一窗口）");
        else
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护成功");
    }
    else if (view.state == NOTIFY_VIEW_FAILED) {
        if (view.has_effective && view.ok_count > 1)
            StringCchPrintfW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护失败（其余 %d 个窗口仍受保护）", view.ok_count);
        else if (view.has_effective)
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护失败（另一窗口仍受保护）");
        else
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 保护失败");
    }
    else if (view.state == NOTIFY_VIEW_STOPPING) {
        StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 正在停止保护");
    }
    else if (view.state == NOTIFY_VIEW_STOP_FAILED) {
        if (view.has_effective)
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 停止失败（仍在保护）");
        else
            StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 停止失败");
    }
    else {
        StringCchCopyW(tip, ARRAYSIZE(tip), L"JiYuBlind - 已停止");
    }

    g_op_state = view.state == NOTIFY_VIEW_NOT_STARTED ? NOTIFY_OP_NOT_STARTED
               : view.state == NOTIFY_VIEW_APPLYING ? NOTIFY_OP_APPLYING
               : view.state == NOTIFY_VIEW_PROTECTED ? NOTIFY_OP_SUCCESS
               : view.state == NOTIFY_VIEW_STOPPED ? NOTIFY_OP_STOPPED
               : NOTIFY_OP_FAILED;

    if (ctx->window_hwnd != NULL) {
        NOTIFYICONDATAW nid;
        ZeroMemory(&nid, sizeof(nid));
        nid.cbSize = sizeof(NOTIFYICONDATAW);
        nid.hWnd = ctx->window_hwnd;
        nid.uID = 1001;
        nid.uFlags = NIF_TIP | NIF_ICON;
        if (ctx->panel_ctx.pending_ico != NULL) {
            nid.hIcon = (view.state == NOTIFY_VIEW_PROTECTED)
                ? ctx->panel_ctx.using_ico : ctx->panel_ctx.pending_ico;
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
