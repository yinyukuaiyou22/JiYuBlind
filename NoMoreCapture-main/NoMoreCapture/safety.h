#pragma once

#include <windows.h>
#include <stdbool.h>

struct context;

bool safety_acquire_single_instance(struct context* ctx);
void safety_init(struct context* ctx);
void safety_shutdown(struct context* ctx);
void safety_autostart_apply(struct context* ctx, bool enable);
void safety_update_power(struct context* ctx);
void safety_on_power(struct context* ctx, WPARAM wparam);
void safety_on_session(struct context* ctx, WPARAM wparam);
void safety_on_display_change(struct context* ctx);
bool safety_confirm_exit(struct context* ctx, HWND owner);
UINT safety_show_panel_message(void);
