#pragma once

#include <windows.h>
#include <stdbool.h>

struct context;

void diag_init(struct context* ctx);
void diag_shutdown(struct context* ctx);
void diag_trigger_now(struct context* ctx);
void diag_reschedule(struct context* ctx);
