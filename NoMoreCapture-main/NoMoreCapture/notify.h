#pragma once

#include <windows.h>

struct context;

/* 全部异步函数线程安全：从 update/diag/guard worker 线程调用只会 PostMessage。
   真正的托盘气泡与控件更新只在主线程执行。 */
void notify_init(struct context* ctx);
void notify_shutdown(void);

void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags);
void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags);
/* 全屏范围等已按事件去重的提示：每次新事件必须弹出，不受通用“同文案 60 秒”去重限制。
   同一异常持续期间由调用方（guard 的 event_id）保证不会重复调用。 */
void notify_balloon_async_force(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags);
void notify_refresh_status_async(struct context* ctx);
void notify_refresh_status(struct context* ctx);

void notify_set_update_text(const wchar_t* text);
void notify_set_diag_text(const wchar_t* text);
void notify_set_notice_text(const wchar_t* text);

/* 当前列表选择与操作结果分开记录：切换选择只更新选择，不执行任何操作。 */
void notify_set_selection(struct context* ctx, HWND selected_hwnd);
void notify_operation_begin(struct context* ctx, HWND target_hwnd);
void notify_operation_failed(struct context* ctx, HWND target_hwnd, const wchar_t* detail);
void notify_operation_stopped(struct context* ctx);
void notify_operation_stopping(struct context* ctx, HWND target_hwnd);
void notify_operation_stop_failed(struct context* ctx, const wchar_t* detail);
const wchar_t* notify_operation_failure_for(struct context* ctx, HWND hwnd);

/* 面板与托盘共用的单一状态视图：现状（当前有效保护/处理中/停止中）与
   最近一次尝试的结果分开表达，避免各处自行推断出矛盾文案。 */
enum notify_view_state {
    NOTIFY_VIEW_NOT_STARTED = 0,
    NOTIFY_VIEW_APPLYING,
    NOTIFY_VIEW_PROTECTED,
    NOTIFY_VIEW_FAILED,
    NOTIFY_VIEW_STOPPING,
    NOTIFY_VIEW_STOPPED,
    NOTIFY_VIEW_STOP_FAILED
};

struct notify_view {
    int state;
    int active_count;
    int ok_count;
    int pending_count;
    int fail_count;
    bool has_effective;
    HWND effective_hwnd;
    bool selected_is_effective;
    bool selected_is_pending;
    bool selected_failed;
    HWND pending_hwnd;
    HWND attempt_hwnd;
    bool last_attempt_failed;
    HWND last_failure_hwnd;
    wchar_t failure_detail[200];
    bool stop_pending;
    bool stop_failed;
    wchar_t stop_detail[200];
    /* 全屏范围状态（与操作结果分开；仅在有依据或需要核对时非零） */
    int scope_kind;
    HWND scope_candidate;
    HWND scope_source;
    DWORD scope_event_id;
};

void notify_get_view(struct context* ctx, HWND selected_hwnd, struct notify_view* out);

void notify_handle_message(struct context* ctx, UINT msg, WPARAM wparam, LPARAM lparam);
