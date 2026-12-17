#pragma once

#include <windows.h>

struct context;

/* 全部异步函数线程安全：从 update/diag/guard worker 线程调用只会 PostMessage。
   真正的托盘气泡与控件更新只在主线程执行。 */
void notify_init(struct context* ctx);
void notify_shutdown(void);

void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags);
void notify_balloon_now(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags);
void notify_refresh_status_async(struct context* ctx);
void notify_refresh_status(struct context* ctx);

void notify_set_update_text(const wchar_t* text);
void notify_set_diag_text(const wchar_t* text);
void notify_set_notice_text(const wchar_t* text);

void notify_handle_message(struct context* ctx, UINT msg, WPARAM wparam, LPARAM lparam);
