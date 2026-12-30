#pragma once

#include <windows.h>
#include <stdbool.h>

struct context;

/* 构建期可覆盖默认更新端点/更新密钥（与 telemetry 默认值同理）。
   释放构建若不想依赖 ini，可在 vcxproj 的 PreprocessorDefinitions 里定义。 */
#ifndef JYB_UPDATE_DEFAULT_URL
#define JYB_UPDATE_DEFAULT_URL L""
#endif
#ifndef JYB_UPDATE_DEFAULT_KEY
#define JYB_UPDATE_DEFAULT_KEY L""
#endif

/* 命令行 --apply-update 助手模式：返回 -1 表示不是更新模式，>=0 表示已处理并应退出 */
int update_try_command_line(void);

/* 启动最早阶段：检查 pending 更新并拉起新 exe 助手；返回 true 表示当前进程应退出。
   background_mode=true 时把 --background 传给更新助手和新 exe，替换后仍驻留托盘。 */
bool update_apply_pending_early(bool background_mode);

/* 启动生命周期的两个挂点 */
void update_after_tel_init(struct context* ctx);
void update_ui_ready(struct context* ctx);

void update_init(struct context* ctx);
void update_shutdown(struct context* ctx);
void update_trigger_check(struct context* ctx);
