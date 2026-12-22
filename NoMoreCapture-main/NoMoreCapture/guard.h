#pragma once

/*
 * guard —— 亲和性对账/兜底模块
 *
 * 为什么需要它：SetWindowDisplayAffinity 是"每个窗口一份"的状态，只在设置的那一刻写一次。
 * 实测（.probe/reset_probe_result.txt）：同一 HWND 上隐藏/显示、切全屏、最小化还原、
 * 改分辨率都不会丢；**窗口销毁重建（新 HWND）必丢**。浏览器切 HTML5 全屏、GPU 进程重启、
 * 应用自己重建主窗口、被远控改了显示拓扑后应用重建窗口，都会走到"重建"这条路上。
 * 老实现只在 WinEvent 的 CREATE/SHOW 时刻注入一次，白名单还按 HWND 记账，
 * 于是新窗口既不在名单里、也没有任何机制回头补 => 表现为"隔一段时间失效一次"、
 * "全屏/多标签窗口被看到"。
 *
 * 本模块的分工：
 *   - 目标进程内的载荷自己守护（payload.c：每 200ms 对齐本进程所有顶层窗口）
 *   - 宿主这边只做"策略对账"：哪些进程该被保护、进程重启/换 HWND 后重新绑定，
 *     并且**每 2s 一拍、每 60s 全量重发一次**，宿主或载荷任一边挂掉都能自愈。
 */

struct context;

bool guard_init(struct context* ptr_ctx);
void guard_shutdown(struct context* ptr_ctx);

/* 多窗口保护控制：可同时保护多个明确 HWND，不扩散到同进程其它窗口。
   guard_arm_window 追加/刷新一个目标并保留列表里已有的目标；
   guard_disarm_window 只移除指定目标；guard_disarm_all 停止全部。 */
bool guard_arm_window(struct context* ptr_ctx, HWND target_hwnd);
bool guard_disarm_window(struct context* ptr_ctx, HWND target_hwnd);
bool guard_disarm_all(struct context* ptr_ctx);
bool guard_is_armed(struct context* ptr_ctx);
int  guard_target_count(struct context* ptr_ctx);
bool guard_is_target_armed(struct context* ptr_ctx, HWND target_hwnd);
HWND guard_target_hwnd(struct context* ptr_ctx);

/* 旧接口保留符号；不再按全局/白名单范围启用保护 */
bool guard_arm(struct context* ptr_ctx, bool on);           /* 仅 on=false 等价于停止全部 */
void guard_kick(struct context* ptr_ctx);                   /* 有窗口事件了，尽快对账一次 */
void guard_tick(struct context* ptr_ctx);                   /* 定时器/消息驱动的对账主体 */
void guard_flush(struct context* ptr_ctx, DWORD timeout_ms);/* 等 worker 把当前这轮下发做完 */
void guard_remove_all(struct context* ptr_ctx);             /* 撤销所有保护（退出/取消应用） */
void guard_force_reapply(struct context* ptr_ctx);          /* 唤醒/锁屏/显示变化后强制重发 */

/* 状态查询（供托盘/看门狗/日志使用） */
struct guard_status_snapshot {
    int active;
    int ok;
    int fail;
    int pending;
    DWORD degraded_err;
    wchar_t fail_img[64];
};
void guard_get_status(struct context* ptr_ctx, struct guard_status_snapshot* out);
void guard_get_target_status(struct context* ptr_ctx, HWND target_hwnd,
                             struct guard_status_snapshot* out);

/* 旧规则不自动恢复（保留接口避免旧调用方链接失败） */
void guard_restore_saved(struct context* ptr_ctx);
void guard_sync_saved_entries(struct context* ptr_ctx, bool is_global_mode);

/* 旧白名单记账接口（新流程用 entries 维护当前多窗口保护名单） */
void guard_clear_entries(struct context* ptr_ctx);
bool guard_add_entry(struct context* ptr_ctx, HWND hwnd);
int  guard_count(struct context* ptr_ctx);
HWND guard_hwnd_at(struct context* ptr_ctx, int index);
bool guard_has_process(struct context* ptr_ctx, DWORD pid);