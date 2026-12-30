#pragma once

#include <windows.h>
#include <stdbool.h>

struct context;

bool safety_acquire_single_instance(struct context* ctx, bool background_mode);
/* 传给 safety_show_panel_message() 广播的 lParam：后台/非交互重复启动时只通知，不唤起面板、不抢前台 */
#define SAFETY_SHOW_PANEL_SILENT 1
void safety_init(struct context* ctx);
void safety_shutdown(struct context* ctx);
bool safety_autostart_apply(struct context* ctx, bool enable);
void safety_update_power(struct context* ctx);
void safety_on_power(struct context* ctx, WPARAM wparam);
void safety_on_session(struct context* ctx, WPARAM wparam);
void safety_on_display_change(struct context* ctx);
bool safety_confirm_exit(struct context* ctx, HWND owner);
UINT safety_show_panel_message(void);
