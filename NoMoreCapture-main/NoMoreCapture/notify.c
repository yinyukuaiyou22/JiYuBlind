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
    BOOL force;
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
    g_balloon_initialized = 0;
    g_last_balloon_tick = 0;
    g_last_balloon_text[0] = L'\0';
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
    {
        struct guard_scope_snapshot sc;
        ZeroMemory(&sc, sizeof(sc));
        if (ctx != NULL) guard_get_scope_status(ctx, &sc);
        out->scope_kind = sc.kind;
        out->scope_candidate = sc.candidate_hwnd;
        out->scope_source = sc.source_hwnd;
        out->scope_event_id = sc.event_id;
    }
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
    struct guard_scope_snapshot scope;
    ZeroMemory(&scope, sizeof(scope));
    if (ctx != NULL) guard_get_scope_status(ctx, &scope);

    wchar_t panel_text[1024];
    wchar_t tip[160];
    wchar_t update_text[200];
    wchar_t diag_text[200];
    wchar_t notice_text[240];

    /* 面板第一行（IDC_SCOPE_HINT）与第二行（IDC_SUMMARY_HINT）由 control_panel.c
       独占；本控件只承载次要信息（窗口模式、失败原因、公告/更新/诊断），
       不再生成“当前操作/当前有效保护”汇总行，也不重复拼接范围提示。 */
    wchar_t mode_line[64];
    mode_line[0] = L'\0';
    if (g_selected_hwnd != NULL && ctx != NULL) {
        int dm = guard_window_display_mode(g_selected_hwnd);
        const wchar_t* dm_text = dm == GUARD_DISPLAY_FULLSCREEN ? L"全屏"
                               : dm == GUARD_DISPLAY_MAXIMIZED ? L"最大化"
                               : dm == GUARD_DISPLAY_UNKNOWN ? L"全屏待确认"
                               : L"普通";
        StringCchPrintfW(mode_line, ARRAYSIZE(mode_line), L"窗口模式：%ls", dm_text);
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

    /* IDC_PROTECT_STATUS 只放次要信息；主状态/汇总/范围提示分别由面板前两行独占，
       此处不得再拼接 scope_text 或“当前操作/当前有效保护”，避免同一信息重复显示。 */
    StringCchCopyW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"");
    if (mode_line[0] != L'\0') {
        StringCchCopyW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), mode_line);
    }
    /* 失败具体原因：仅当失败属于当前所选窗口，或未选择窗口（全局查看）时展示，
       避免选中已正常的 A 时把 B 的失败原因错挂到 A。 */
    if (view.state == NOTIFY_VIEW_FAILED && view.failure_detail[0] != L'\0' &&
        (view.selected_failed || g_selected_hwnd == NULL)) {
        if (panel_text[0] != L'\0')
            StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"失败原因：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), view.failure_detail);
    }
    if (view.state == NOTIFY_VIEW_STOP_FAILED && view.stop_detail[0] != L'\0') {
        if (panel_text[0] != L'\0')
            StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"停止失败原因：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), view.stop_detail);
    }
    if (notice_text[0] != L'\0') {
        if (panel_text[0] != L'\0')
            StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"公告：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), notice_text);
    }
    if (update_text[0] != L'\0') {
        if (panel_text[0] != L'\0')
            StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"更新：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), update_text);
    }
    if (diag_text[0] != L'\0') {
        if (panel_text[0] != L'\0')
            StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"\n");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), L"诊断包：");
        StringCchCatW(panel_text, sizeof(panel_text) / sizeof(panel_text[0]), diag_text);
    }

    if (ctx->panel_ctx.panel_hwnd != NULL && IsWindow(ctx->panel_ctx.panel_hwnd)) {
        SetDlgItemTextW(ctx->panel_ctx.panel_hwnd, IDC_PROTECT_STATUS, panel_text);
        PostMessageW(ctx->panel_ctx.panel_hwnd, WM_JYB_PANEL_UPDATE, 0, 0);
    }

    /* 托盘 tooltip 必须是全局摘要：只使用 guard 全局计数与全局停止状态，
       不随 g_selected_hwnd 或 view.state 的选择感知分支变化（选中行只影响
       面板第一行与详情区）。“已应用”仅来自 guard 确认 ok 的 ok_count。 */
    int tip_ok = view.ok_count;
    int tip_pending = view.pending_count;
    int tip_fail = view.fail_count;
    wchar_t counts[128];
    wchar_t seg[64];
    counts[0] = L'\0';
    bool any_count = false;
    if (tip_ok > 0) {
        StringCchPrintfW(seg, ARRAYSIZE(seg), L"已应用 %d", tip_ok);
        StringCchCopyW(counts, ARRAYSIZE(counts), seg);
        any_count = true;
    }
    if (tip_pending > 0) {
        if (any_count) StringCchCatW(counts, ARRAYSIZE(counts), L"，");
        StringCchPrintfW(seg, ARRAYSIZE(seg), L"处理中 %d", tip_pending);
        StringCchCatW(counts, ARRAYSIZE(counts), seg);
        any_count = true;
    }
    if (tip_fail > 0) {
        if (any_count) StringCchCatW(counts, ARRAYSIZE(counts), L"，");
        StringCchPrintfW(seg, ARRAYSIZE(seg), L"失败 %d", tip_fail);
        StringCchCatW(counts, ARRAYSIZE(counts), seg);
        any_count = true;
    }
    /* 同步拒绝（窗口未入名单、st.fail 未计数）也不能在 tooltip 被成功项掩盖。 */
    if (tip_fail == 0 && view.last_attempt_failed) {
        if (any_count) StringCchCatW(counts, ARRAYSIZE(counts), L"，");
        StringCchCatW(counts, ARRAYSIZE(counts), L"失败 1");
        any_count = true;
    }

    wchar_t base[160];
    base[0] = L'\0';
    if (view.stop_failed) {
        StringCchCopyW(base, ARRAYSIZE(base),
                       view.has_effective ? L"停止失败，仍在保护，请重试停止"
                                          : L"停止失败，请重试停止");
    }
    else if (view.stop_pending) {
        StringCchCopyW(base, ARRAYSIZE(base), L"正在停止保护…");
    }
    else if (!armed) {
        StringCchCopyW(base, ARRAYSIZE(base),
                       view.state == NOTIFY_VIEW_NOT_STARTED ? L"未开启保护" : L"已停止");
    }
    else if (any_count) {
        StringCchCopyW(base, ARRAYSIZE(base), counts);
        if (tip_ok == 0 && tip_pending == 0 &&
            (tip_fail > 0 || view.last_attempt_failed)) {
            StringCchCatW(base, ARRAYSIZE(base), L"，请重试");
        }
    }
    else {
        StringCchCopyW(base, ARRAYSIZE(base), L"正在应用保护…");
    }

    /* 范围异常为全局状态，覆盖主摘要；若同时存在失败/处理中计数，追加在后面，
       保证“已应用 X，失败 Y”不会因范围提示被丢掉。 */
    const wchar_t* scope_tip = NULL;
    if (scope.kind == GUARD_SCOPE_NO_WINDOWS) {
        scope_tip = L"已无保护窗口";
    }
    else if (scope.kind == GUARD_SCOPE_UNJOINED_FULLSCREEN) {
        scope_tip = L"全屏窗口尚未加入";
    }
    else if (scope.kind == GUARD_SCOPE_ORIGINAL_CLOSED) {
        scope_tip = L"原窗口已关闭，请核对全屏窗口";
    }
    else if (scope.kind == GUARD_SCOPE_UNCERTAIN) {
        scope_tip = L"全屏待确认";
    }
    if (scope_tip != NULL) {
        StringCchPrintfW(tip, ARRAYSIZE(tip), L"JiYuBlind - %ls", scope_tip);
        if (armed && any_count) {
            StringCchCatW(tip, ARRAYSIZE(tip), L"；");
            StringCchCatW(tip, ARRAYSIZE(tip), counts);
        }
    }
    else {
        StringCchPrintfW(tip, ARRAYSIZE(tip), L"JiYuBlind - %ls", base);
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

static void notify_balloon_show(struct context* ctx, const wchar_t* title, const wchar_t* text,
                                DWORD flags, bool force) {
    if (ctx == NULL || ctx->window_hwnd == NULL || text == NULL || text[0] == L'\0') return;
    DWORD now = GetTickCount();
    /* 同一内容 60 秒内不重复弹，避免动画/错误风暴刷屏；
       已按事件去重的新事件（force）必须绕过，否则解除后 60 秒内重现会被吞掉。 */
    if (!force && g_balloon_initialized && g_last_balloon_text[0] != L'\0' &&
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

void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    notify_balloon_show(ctx, title, text, flags, false);
}

static void notify_balloon_async_common(struct context* ctx, const wchar_t* title, const wchar_t* text,
                                        DWORD flags, BOOL force) {
    if (ctx == NULL || ctx->window_hwnd == NULL || text == NULL || text[0] == L'\0') return;
    struct balloon_req* req = (struct balloon_req*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*req));
    if (req == NULL) return;
    StringCchCopyW(req->title, sizeof(req->title) / sizeof(req->title[0]),
                   title != NULL ? title : L"JiYuBlind");
    StringCchCopyW(req->text, sizeof(req->text) / sizeof(req->text[0]), text);
    req->flags = flags;
    req->force = force;
    if (!PostMessageW(ctx->window_hwnd, WM_JYB_NOTIFY, 0, (LPARAM)req)) {
        HeapFree(GetProcessHeap(), 0, req);
    }
}

void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    notify_balloon_async_common(ctx, title, text, flags, FALSE);
}

void notify_balloon_async_force(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    notify_balloon_async_common(ctx, title, text, flags, TRUE);
}

void notify_handle_message(struct context* ctx, UINT msg, WPARAM wparam, LPARAM lparam) {
    (void)wparam;
    if (msg == WM_JYB_NOTIFY) {
        struct balloon_req* req = (struct balloon_req*)lparam;
        if (req != NULL) {
            notify_balloon_show(ctx, req->title, req->text, req->flags, req->force != FALSE);
            HeapFree(GetProcessHeap(), 0, req);
        }
    }
    else if (msg == WM_JYB_STATUS) {
        notify_refresh_status(ctx);
    }
}
