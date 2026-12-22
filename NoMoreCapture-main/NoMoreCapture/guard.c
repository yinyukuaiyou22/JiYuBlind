// guard.c —— 亲和性对账（兜底保险）
//
// 目标：只要用户点过"应用"，之后就再也不需要他手动再点一次。
//   1) 每 GUARD_TICK_MS 一拍：按当前模式算出"应该被保护"的进程集合
//   2) 进程级下发：同一个进程只注入一次，进程内的载荷（payload.c）自己守着所有顶层窗口
//   3) 白名单按进程记账：窗口销毁重建 / 进程重启后，按映像名重新绑定
//   4) 每 GUARD_FORCE_MS 全量重发一次，防止载荷里的守护线程意外死掉
//
// 线程模型：对账在 UI 线程（EnumWindows + 少量系统调用，微秒级），
//          真正阻塞的注入（CreateRemoteThread / WaitForSingleObject）全在 worker 线程，
//          所以 WinEvent 钩子不再阻塞消息循环，也不会再因为 UI 线程被同步注入卡住而丢事件。

#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

enum {
    g_f_a = 0, // 捕获
    g_f_b = 1,
    g_f_c = 2, // 白名单模式
    g_f_d = 3, // 穿透模式
    g_f_e = 4,
    g_f_f = 5,
    g_f_g = 6,
    g_f_h = 7
};

#define GUARD_TIMER_ID        0x6A2D
#define GUARD_TICK_MS         2000    /* 对账周期 */
#define GUARD_PID_RECHECK_MS  15000   /* 同一进程多久重发一次 */
#define GUARD_FORCE_MS        60000   /* 全量重发周期 */
#define GUARD_PID_RETRY_MS    15000   /* 上一次下发失败时，多久再试（分层窗口/受保护进程会一直失败） */

static DWORD guard_last_summary = 0;  /* 上一分钟汇总的 tick */

static DWORD guard_affinity(struct context* ptr_ctx) {
    return (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, g_f_d) != 0) ? WDA_EXCLUDEFROMCAPTURE : WDA_MONITOR;
}

static bool guard_is_system_window(struct context* ptr_ctx, HWND hwnd) {
    wchar_t cls[64] = { 0 };
    if (hwnd == NULL) return true;
    if (hwnd == ptr_ctx->window_hwnd || hwnd == ptr_ctx->panel_ctx.panel_hwnd) return true;
    if (decoy_is_own_window(ptr_ctx, hwnd)) return true;
    GetClassNameW(hwnd, cls, 64);
    return wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"ForegroundStaging") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
           wcscmp(cls, L"ApplicationFrameWindow") == 0 ||
           wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0;
}

/* ------------------------------------------------------------------ */
/* worker：所有阻塞的注入都放这里                                        */
/* ------------------------------------------------------------------ */

static bool guard_has_pending_locked(struct context* ptr_ctx) {
    int i;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].pending) return true;
    }
    return false;
}

static void guard_run_pending(struct context* ptr_ctx) {
    int i;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        struct guard_pid_state job;
        bool has = false;

        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (ptr_ctx->guard.pids[i].pending && ptr_ctx->guard.pids[i].hwnd != NULL) {
            ptr_ctx->guard.pids[i].pending = 0;
            job = ptr_ctx->guard.pids[i];
            has = true;
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        if (!has) continue;
        if (!IsWindow(job.hwnd)) continue;   /* 窗口没了：下一拍重新找一个 */

        {
            bool ok;
            DWORD err = 0;
            char img[64];
            ok = do_inject_anti_capture(job.pid, job.hwnd, job.want, &ptr_ctx->inject_ctx, &err);
            tel_img_of(job.pid, img, (int)sizeof(img));
            /* 每条都是"按进程下发"的结果：失败时 img+err 能直接定位是哪个程序 */
            tel_event(ok ? TEL_LVL_INFO : TEL_LVL_WARN, "guard.job", img,
                      ok ? (job.want == WDA_NONE ? "released" : "injected") : "injection failed",
                      (long)job.pid, (long)job.want, ok ? 1 : 0);
            EnterCriticalSection(&ptr_ctx->guard.lock);
            if (ptr_ctx->guard.pids[i].pid == job.pid) {
                bool release_slot = (job.want == WDA_NONE &&
                    (ptr_ctx->guard.target_pid != job.pid || !ptr_ctx->guard.armed));
                ptr_ctx->guard.pids[i].ok = ok;
                ptr_ctx->guard.pids[i].last_try = GetTickCount();
                ptr_ctx->guard.pids[i].last_err = ok ? 0 : err;
                if (ok) {
                    ptr_ctx->guard.pids[i].last_ok = ptr_ctx->guard.pids[i].last_try;
                }
                if (release_slot) {
                    ZeroMemory(&ptr_ctx->guard.pids[i], sizeof(ptr_ctx->guard.pids[i]));
                }
            }
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            /* 只在失败状态变化/错误码变化时记一条降级事件，避免每 15 秒刷屏 */
            if (!ok && job.want != WDA_NONE && (!job.ok || job.last_err != err)) {
                tel_event(TEL_LVL_WARN, "guard.degraded", img,
                          err == 8 ? "wda_error_8" : "affinity_failed",
                          (long)job.pid, (long)job.want, (long)err);
                if (err == 8) {
                    static DWORD last_degraded_balloon = 0;
                    DWORD now_tick = GetTickCount();
                    if (last_degraded_balloon == 0 ||
                        (DWORD)(now_tick - last_degraded_balloon) >= 300000) {
                        wchar_t wimg[64] = { 0 };
                        last_degraded_balloon = now_tick;
                        MultiByteToWideChar(CP_UTF8, 0, img, -1, wimg,
                                            (int)(sizeof(wimg) / sizeof(wimg[0])) - 1);
                        wchar_t msg[256];
                        StringCchPrintfW(msg, sizeof(msg) / sizeof(msg[0]),
                            L"有窗口无法防录屏：%ls（分层窗口，错误 8）；详情见控制面板状态",
                            wimg[0] ? wimg : L"未知程序");
                        notify_balloon_async(ptr_ctx, L"JiYuBlind - 保护降级", msg, NIIF_WARNING);
                    }
                }
                notify_refresh_status_async(ptr_ctx);
            }
        }
    }
}

static DWORD WINAPI guard_worker_proc(LPVOID param) {
    struct context* ptr_ctx = (struct context*)param;
    if (ptr_ctx == NULL) return 0;
    for (;;) {
        WaitForSingleObject(ptr_ctx->guard.wake, 1000);
        if (InterlockedCompareExchange(&ptr_ctx->guard.stop, 0, 0) != 0) break;
        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (guard_has_pending_locked(ptr_ctx)) {
            ResetEvent(ptr_ctx->guard.idle);
            InterlockedExchange(&ptr_ctx->guard.busy, 1);
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            guard_run_pending(ptr_ctx);
        }
        else {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
        }
        /* busy 清零和 idle 置信号必须在同一把锁里完成：
           guard_flush 在同一把锁里检查 busy 并 ResetEvent，否则会
           在 worker 刚 SetEvent 之后把事件重置掉，白等一个超时。 */
        EnterCriticalSection(&ptr_ctx->guard.lock);
        InterlockedExchange(&ptr_ctx->guard.busy, 0);
        SetEvent(ptr_ctx->guard.idle);
        LeaveCriticalSection(&ptr_ctx->guard.lock);
    }
    return 0;
}

/* 请求"把某个进程对齐到 want"；同一进程 GUARD_PID_RECHECK_MS 内不重复下发 */
static void guard_request_pid(struct context* ptr_ctx, DWORD pid, HWND hwnd, DWORD want, bool force) {
    struct guard_pid_state* slot = NULL;
    struct guard_pid_state* victim = NULL;
    DWORD now = GetTickCount();
    int i;

    if (pid == 0 || hwnd == NULL) return;
    /* 全局模式会枚举到本程序自己的预览窗/消息框；绝不把 payload 注入自己 */
    if (pid == GetCurrentProcessId()) return;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].pid == pid) { slot = &ptr_ctx->guard.pids[i]; break; }
    }
    if (slot == NULL) {
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            if (ptr_ctx->guard.pids[i].pid == 0) { slot = &ptr_ctx->guard.pids[i]; break; }
        }
    }
    if (slot == NULL) {
        /* 满了：优先顶掉最久没成功过的那个 */
        victim = &ptr_ctx->guard.pids[0];
        for (i = 1; i < GUARD_MAX_PIDS; i++) {
            if (ptr_ctx->guard.pids[i].last_ok < victim->last_ok) victim = &ptr_ctx->guard.pids[i];
        }
        slot = victim;
        ZeroMemory(slot, sizeof(*slot));
    }
    if (slot->pid != pid) {
        ZeroMemory(slot, sizeof(*slot));
        slot->pid = pid;
    }
    slot->hwnd = hwnd;
    if (!force) {
        if (slot->ok && slot->want == want && (now - slot->last_ok) < GUARD_PID_RECHECK_MS) {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return;
        }
        /* 刚失败过就先别试了：per-pixel-alpha 分层窗口（error 8）之类的目标
           每拍重试一次纯属浪费，而且会反复往目标进程里起远程线程 */
        if (!slot->ok && slot->last_try != 0 && (now - slot->last_try) < GUARD_PID_RETRY_MS) {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return;
        }
    }
    slot->want = want;
    slot->pending = 1;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    SetEvent(ptr_ctx->guard.wake);
}

/* ------------------------------------------------------------------ */
/* 白名单记账                                                          */
/* ------------------------------------------------------------------ */

static void guard_fill_entry(struct guard_entry* entry, HWND hwnd) {
    wchar_t path[MAX_PATH] = { 0 };
    DWORD size = MAX_PATH;
    HANDLE proc;
    DWORD pid = 0;

    ZeroMemory(entry, sizeof(*entry));
    entry->hwnd = hwnd;
    GetWindowThreadProcessId(hwnd, &pid);
    entry->pid = pid;
    if (pid == 0) return;
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == NULL) return;
    if (QueryFullProcessImageNameW(proc, 0, path, &size)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        StringCchCopyW(entry->exe, MAX_PATH, name ? name + 1 : path);
    }
    CloseHandle(proc);
}

void guard_clear_entries(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    ptr_ctx->guard.count = 0;
    ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
    LeaveCriticalSection(&ptr_ctx->guard.lock);
}

bool guard_add_entry(struct context* ptr_ctx, HWND hwnd) {
    struct guard_entry fresh;
    int i;

    if (ptr_ctx == NULL || hwnd == NULL || !IsWindow(hwnd)) return false;
    guard_fill_entry(&fresh, hwnd);
    if (fresh.pid == 0) return false;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (i = 0; i < ptr_ctx->guard.count; i++) {
        /* 同一进程只留一条：真正的保护单位是进程，不是单个窗口 */
        if (ptr_ctx->guard.entries[i].pid == fresh.pid) {
            ptr_ctx->guard.entries[i].hwnd = hwnd;
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return true;
        }
    }
    if (ptr_ctx->guard.count >= GUARD_MAX_ENTRIES) {
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        return false;
    }
    ptr_ctx->guard.entries[ptr_ctx->guard.count++] = fresh;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return true;
}

int guard_count(struct context* ptr_ctx) {
    int n;
    if (ptr_ctx == NULL) return 0;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    n = ptr_ctx->guard.count;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return n;
}

HWND guard_hwnd_at(struct context* ptr_ctx, int index) {
    HWND hwnd = NULL;
    if (ptr_ctx == NULL) return NULL;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    if (index >= 0 && index < ptr_ctx->guard.count) {
        hwnd = ptr_ctx->guard.entries[index].hwnd;
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return hwnd;
}

bool guard_has_process(struct context* ptr_ctx, DWORD pid) {
    bool found = false;
    int i;
    if (ptr_ctx == NULL || pid == 0) return false;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (i = 0; i < ptr_ctx->guard.count; i++) {
        if (ptr_ctx->guard.entries[i].pid == pid) { found = true; break; }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return found;
}

/* 按映像名找同应用的窗口（进程重启 / 窗口重建后重新绑定） */
struct guard_find_ctx {
    const wchar_t* exe;
    HWND found;
    DWORD pid;
};

static BOOL CALLBACK guard_find_enum(HWND hwnd, LPARAM lparam) {
    struct guard_find_ctx* f = (struct guard_find_ctx*)lparam;
    wchar_t path[MAX_PATH] = { 0 };
    wchar_t name[MAX_PATH] = { 0 };
    DWORD size = MAX_PATH;
    DWORD pid = 0;
    HANDLE proc;

    if (!IsWindowVisible(hwnd)) return TRUE;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return TRUE;
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == NULL) return TRUE;
    if (QueryFullProcessImageNameW(proc, 0, path, &size)) {
        const wchar_t* base = wcsrchr(path, L'\\');
        StringCchCopyW(name, MAX_PATH, base ? base + 1 : path);
    }
    CloseHandle(proc);
    if (name[0] != L'\0' && _wcsicmp(name, f->exe) == 0) {
        f->found = hwnd;
        f->pid = pid;
        return FALSE;
    }
    return TRUE;
}

/* 把失效的条目重新绑到同应用的活动窗口上 */
static void guard_rebind_entries(struct context* ptr_ctx) {
    int i;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (i = 0; i < ptr_ctx->guard.count; i++) {
        struct guard_entry* e = &ptr_ctx->guard.entries[i];
        DWORD pid = 0;
        DWORD old_pid = e->pid;

        if (e->hwnd != NULL && IsWindow(e->hwnd)) {
            GetWindowThreadProcessId(e->hwnd, &pid);
            if (pid != 0) { e->pid = pid; continue; }
        }
        e->hwnd = NULL;
        e->pid = 0;
        if (e->exe[0] != L'\0') {
            struct guard_find_ctx f;
            f.exe = e->exe;
            f.found = NULL;
            f.pid = 0;
            EnumWindows(guard_find_enum, (LPARAM)&f);
            if (f.found != NULL) {
                e->hwnd = f.found;
                e->pid = f.pid;
                /* 进程重启/窗口重建后的重绑：这是"用着用着失效"的关键环节 */
                tel_event(TEL_LVL_INFO, "guard.rebind", "", "rebound by image name",
                          (long)old_pid, (long)f.pid, 0);
            }
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
}

/* ------------------------------------------------------------------ */
/* 对账主体                                                            */
/* ------------------------------------------------------------------ */

struct guard_walk_ctx {
    struct context* ptr_ctx;
    DWORD want;
};

static BOOL CALLBACK guard_global_enum(HWND hwnd, LPARAM lparam) {
    struct guard_walk_ctx* w = (struct guard_walk_ctx*)lparam;
    DWORD pid = 0;
    DWORD cloak = 0;

    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    if (guard_is_system_window(w->ptr_ctx, hwnd)) return TRUE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloak, sizeof(cloak))) && cloak != 0) return TRUE;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return TRUE;
    if (is_unsafe_process_pid(pid)) return TRUE;    /* explorer / dwm / shell / UWP / IME 等绝不碰 */
    guard_request_pid(w->ptr_ctx, pid, hwnd, w->want, false);
    return TRUE;
}

/* 持久化的白名单映像名：当前还没有对应 entry 时，扫描窗口补上 */
static void guard_ensure_saved_entries(struct context* ptr_ctx) {
    int i;
    for (i = 0; i < GUARD_MAX_ENTRIES; i++) {
        wchar_t exe[MAX_PATH] = { 0 };
        bool exists = false;
        bool has_name = false;
        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (i < ptr_ctx->guard.saved_exe_count && ptr_ctx->guard.saved_exes[i][0] != L'\0') {
            StringCchCopyW(exe, MAX_PATH, ptr_ctx->guard.saved_exes[i]);
            has_name = true;
            for (int j = 0; j < ptr_ctx->guard.count; j++) {
                if (_wcsicmp(ptr_ctx->guard.entries[j].exe, exe) == 0) { exists = true; break; }
            }
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        if (!has_name) continue;
        if (exists) continue;
        {
            struct guard_find_ctx f;
            f.exe = exe;
            f.found = NULL;
            f.pid = 0;
            EnumWindows(guard_find_enum, (LPARAM)&f);
            if (f.found != NULL) {
                if (guard_add_entry(ptr_ctx, f.found)) {
                    tel_event(TEL_LVL_INFO, "guard.restore", "", "auto added from saved whitelist",
                              (long)f.pid, 0, 0);
                }
            }
        }
    }
}

static struct guard_pid_state* guard_find_or_alloc_slot_locked(struct context* ptr_ctx, DWORD pid) {
    int i;
    struct guard_pid_state* slot = NULL;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].pid == pid) return &ptr_ctx->guard.pids[i];
    }
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].pid == 0) {
            slot = &ptr_ctx->guard.pids[i];
            ZeroMemory(slot, sizeof(*slot));
            slot->pid = pid;
            return slot;
        }
    }
    slot = &ptr_ctx->guard.pids[0];
    for (i = 1; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].last_ok < slot->last_ok) slot = &ptr_ctx->guard.pids[i];
    }
    ZeroMemory(slot, sizeof(*slot));
    slot->pid = pid;
    return slot;
}

static void guard_queue_job_locked(struct context* ptr_ctx, DWORD pid, HWND hwnd, DWORD want) {
    struct guard_pid_state* slot;
    if (pid == 0 || hwnd == NULL) return;
    slot = guard_find_or_alloc_slot_locked(ptr_ctx, pid);
    slot->hwnd = hwnd;
    slot->want = want;
    slot->ok = false;
    slot->pending = 1;
    slot->last_try = 0;
    slot->last_err = 0;
}

static void guard_target_lost(struct context* ptr_ctx, DWORD old_pid, const wchar_t* balloon) {
    bool was_active = false;
    HWND old_hwnd = NULL;
    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    old_hwnd = ptr_ctx->guard.target_hwnd;
    if (ptr_ctx->guard.armed || old_hwnd != NULL) {
        int i;
        was_active = true;
        ptr_ctx->guard.armed = false;
        ptr_ctx->guard.target_hwnd = NULL;
        ptr_ctx->guard.target_pid = 0;
        ptr_ctx->guard.target_want = 0;
        ptr_ctx->guard.target_exe[0] = L'\0';
        ptr_ctx->guard.count = 0;
        ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            if (ptr_ctx->guard.pids[i].pid == old_pid &&
                (old_hwnd == NULL || ptr_ctx->guard.pids[i].hwnd == old_hwnd)) {
                ZeroMemory(&ptr_ctx->guard.pids[i], sizeof(ptr_ctx->guard.pids[i]));
            }
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    if (was_active) {
        tel_event(TEL_LVL_WARN, "guard.target_closed", "", "target window unavailable",
                  (long)old_pid, 0, 0);
        if (balloon != NULL) {
            notify_balloon_async(ptr_ctx, L"JiYuBlind - 保护已停止", balloon, NIIF_WARNING);
        }
        notify_refresh_status_async(ptr_ctx);
        safety_update_power(ptr_ctx);
    }
}

bool guard_arm_window(struct context* ptr_ctx, HWND target_hwnd) {
    DWORD pid = 0;
    struct guard_entry fresh;
    HWND target;
    if (ptr_ctx == NULL || target_hwnd == NULL || !IsWindow(target_hwnd)) return false;
    if (ptr_ctx->guard.wake == NULL) return false;
    target = GetAncestor(target_hwnd, GA_ROOT);
    if (target == NULL) target = target_hwnd;
    if (!IsWindow(target)) return false;
    GetWindowThreadProcessId(target, &pid);
    if (pid == 0 || pid == GetCurrentProcessId() || is_unsafe_process_pid(pid)) return false;

    guard_fill_entry(&fresh, target);
    fresh.hwnd = target;
    fresh.pid = pid;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    {
        HWND old_hwnd = ptr_ctx->guard.target_hwnd;
        DWORD old_pid = ptr_ctx->guard.target_pid;
        bool was_armed = ptr_ctx->guard.armed;
        if (was_armed && old_hwnd != NULL && old_hwnd != target &&
            old_pid != 0 && old_pid != pid) {
            /* 切换到一个新进程的窗口：先让旧进程的载荷撤销旧窗口并退出守护 */
            guard_queue_job_locked(ptr_ctx, old_pid, old_hwnd, WDA_NONE);
        }
        /* 同进程切换时，新 JybMaintain 会在载荷内部把旧目标恢复为 WDA_NONE */

        ptr_ctx->guard.target_hwnd = target;
        ptr_ctx->guard.target_pid = pid;
        ptr_ctx->guard.target_want = WDA_EXCLUDEFROMCAPTURE;
        StringCchCopyW(ptr_ctx->guard.target_exe, MAX_PATH, fresh.exe);
        ptr_ctx->guard.entries[0] = fresh;
        ptr_ctx->guard.count = 1;
        ptr_ctx->guard.armed = true;
        ptr_ctx->guard.last_force = GetTickCount();
        guard_queue_job_locked(ptr_ctx, pid, target, WDA_EXCLUDEFROMCAPTURE);
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    tel_event(TEL_LVL_INFO, "guard.apply", "", "single window target", (long)pid, 0, 0);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    notify_refresh_status_async(ptr_ctx);
    safety_update_power(ptr_ctx);
    return true;
}

bool guard_disarm_window(struct context* ptr_ctx) {
    HWND old_hwnd = NULL;
    DWORD old_pid = 0;
    bool was_active = false;
    if (ptr_ctx == NULL) return false;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    old_hwnd = ptr_ctx->guard.target_hwnd;
    old_pid = ptr_ctx->guard.target_pid;
    was_active = ptr_ctx->guard.armed || old_hwnd != NULL;
    ptr_ctx->guard.armed = false;
    ptr_ctx->guard.target_hwnd = NULL;
    ptr_ctx->guard.target_pid = 0;
    ptr_ctx->guard.target_want = 0;
    ptr_ctx->guard.target_exe[0] = L'\0';
    ptr_ctx->guard.count = 0;
    ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
    InterlockedExchange(&ptr_ctx->guard.dirty, 0);
    if (old_hwnd != NULL && old_pid != 0 && IsWindow(old_hwnd)) {
        guard_queue_job_locked(ptr_ctx, old_pid, old_hwnd, WDA_NONE);
    }
    else if (old_pid != 0) {
        int i;
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            if (ptr_ctx->guard.pids[i].pid == old_pid) {
                ZeroMemory(&ptr_ctx->guard.pids[i], sizeof(ptr_ctx->guard.pids[i]));
            }
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    if (was_active) {
        tel_event(TEL_LVL_INFO, "guard.stop", "", "single window stop", (long)old_pid, 0, 0);
        if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
        notify_refresh_status_async(ptr_ctx);
        safety_update_power(ptr_ctx);
    }
    return true;
}

bool guard_is_armed(struct context* ptr_ctx) {
    bool armed;
    if (ptr_ctx == NULL) return false;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    armed = ptr_ctx->guard.armed;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return armed;
}

HWND guard_target_hwnd(struct context* ptr_ctx) {
    HWND hwnd;
    if (ptr_ctx == NULL) return NULL;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    hwnd = ptr_ctx->guard.target_hwnd;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return hwnd;
}

void guard_tick(struct context* ptr_ctx) {
    HWND target;
    DWORD pid;
    DWORD want;
    DWORD real_pid = 0;
    DWORD now;
    bool force = false;

    if (ptr_ctx == NULL || !ptr_ctx->guard.armed) return;
    InterlockedExchange(&ptr_ctx->guard.dirty, 0);
    now = GetTickCount();
    InterlockedExchange(&ptr_ctx->guard.last_tick, (LONG)now);

    EnterCriticalSection(&ptr_ctx->guard.lock);
    target = ptr_ctx->guard.target_hwnd;
    pid = ptr_ctx->guard.target_pid;
    want = ptr_ctx->guard.target_want ? ptr_ctx->guard.target_want : WDA_EXCLUDEFROMCAPTURE;
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    if (target == NULL || !IsWindow(target)) {
        guard_target_lost(ptr_ctx, pid, L"目标窗口已关闭，保护已自动停止。");
        return;
    }
    GetWindowThreadProcessId(target, &real_pid);
    if (real_pid == 0 || real_pid == GetCurrentProcessId() || is_unsafe_process_pid(real_pid)) {
        guard_target_lost(ptr_ctx, pid, L"目标窗口已不可保护，保护已自动停止。");
        return;
    }
    if (real_pid != pid) {
        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (ptr_ctx->guard.target_hwnd == target) {
            ptr_ctx->guard.target_pid = real_pid;
            if (ptr_ctx->guard.count > 0) ptr_ctx->guard.entries[0].pid = real_pid;
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        pid = real_pid;
    }

    if ((DWORD)(now - ptr_ctx->guard.last_force) >= GUARD_FORCE_MS) {
        ptr_ctx->guard.last_force = now;
        force = true;
    }
    guard_request_pid(ptr_ctx, pid, target, want, force);

    /* 清理已处理完的旧目标释放槽（不影响当前目标） */
    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (int i = 0; i < GUARD_MAX_PIDS; i++) {
        struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
        if (s->pid != 0 && s->pid != pid && s->want == WDA_NONE &&
            !s->pending && s->last_try != 0) {
            ZeroMemory(s, sizeof(*s));
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    if ((DWORD)(now - guard_last_summary) >= 60000) {
        struct guard_status_snapshot st;
        guard_last_summary = now;
        guard_get_status(ptr_ctx, &st);
        tel_event(st.fail > 0 ? TEL_LVL_WARN : TEL_LVL_INFO, "guard.summary", "",
                  st.fail > 0 ? "target not protected" : "target protected",
                  st.active, st.ok, st.fail);
        if (ptr_ctx->window_hwnd != NULL &&
            GetWindowThreadProcessId(ptr_ctx->window_hwnd, NULL) == GetCurrentThreadId()) {
            notify_refresh_status(ptr_ctx);
        }
        else {
            notify_refresh_status_async(ptr_ctx);
        }
    }
    if (ptr_ctx->window_hwnd == NULL ||
        GetWindowThreadProcessId(ptr_ctx->window_hwnd, NULL) == GetCurrentThreadId()) {
        safety_update_power(ptr_ctx);
    }
}

static void CALLBACK guard_timer_proc(HWND hwnd, UINT msg, UINT_PTR id, DWORD tick) {
    (void)hwnd; (void)msg; (void)id; (void)tick;
    if (g_ptr_ctx != NULL) {
        guard_tick(g_ptr_ctx);
    }
}

void guard_kick(struct context* ptr_ctx) {
    if (ptr_ctx == NULL || !ptr_ctx->guard.armed) return;
    if (InterlockedExchange(&ptr_ctx->guard.dirty, 1) == 0) {
        if (ptr_ctx->window_hwnd != NULL) {
            PostMessageW(ptr_ctx->window_hwnd, WM_GUARD_TICK, 0, 0);
        }
    }
}

bool guard_arm(struct context* ptr_ctx, bool on) {
    if (ptr_ctx == NULL) return false;
    if (!on) return guard_disarm_window(ptr_ctx);
    /* 旧的白名单/全局自动应用已暂停；新流程必须明确传入目标 HWND。 */
    return false;
}

void guard_remove_all(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) return;
    if (ptr_ctx->guard.armed || ptr_ctx->guard.target_hwnd != NULL) {
        guard_disarm_window(ptr_ctx);
    }
}

void guard_force_reapply(struct context* ptr_ctx) {
    if (ptr_ctx == NULL || !ptr_ctx->guard.armed) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (int i = 0; i < GUARD_MAX_PIDS; i++) {
        struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
        if (s->pid != 0 && s->pid == ptr_ctx->guard.target_pid &&
            s->hwnd == ptr_ctx->guard.target_hwnd) {
            s->ok = false;
            s->want = ptr_ctx->guard.target_want ? ptr_ctx->guard.target_want : WDA_EXCLUDEFROMCAPTURE;
            s->pending = 1;
            s->last_try = 0;
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    ptr_ctx->guard.last_force = GetTickCount();
    tel_event(TEL_LVL_INFO, "guard.rearm", "", "force reapply target", 0, 0, 0);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    guard_kick(ptr_ctx);
    if (GetCurrentThreadId() == GetWindowThreadProcessId(ptr_ctx->window_hwnd, NULL)) {
        guard_tick(ptr_ctx);
    }
}

void guard_sync_saved_entries(struct context* ptr_ctx, bool is_global_mode) {
    (void)ptr_ctx; (void)is_global_mode;
}

void guard_restore_saved(struct context* ptr_ctx) {
    (void)ptr_ctx;
}

void guard_get_status(struct context* ptr_ctx, struct guard_status_snapshot* out) {
    DWORD fail_pid = 0;
    if (out == NULL) return;
    ZeroMemory(out, sizeof(*out));
    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    if (ptr_ctx->guard.armed && ptr_ctx->guard.target_hwnd != NULL &&
        IsWindow(ptr_ctx->guard.target_hwnd)) {
        int i;
        out->active = 1;
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
            if (s->pid == 0 || s->pid != ptr_ctx->guard.target_pid) continue;
            if (s->hwnd != NULL && s->hwnd != ptr_ctx->guard.target_hwnd) continue;
            if (s->ok && s->want == ptr_ctx->guard.target_want) {
                out->ok = 1;
            }
            else if (!s->pending && s->last_try != 0) {
                out->fail = 1;
                out->degraded_err = s->last_err;
                if (fail_pid == 0) fail_pid = s->pid;
            }
            break;
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    if (fail_pid != 0) {
        char img8[64] = { 0 };
        tel_img_of(fail_pid, img8, (int)sizeof(img8));
        if (img8[0] != '\0') {
            MultiByteToWideChar(CP_UTF8, 0, img8, -1, out->fail_img,
                                (int)(sizeof(out->fail_img) / sizeof(out->fail_img[0])) - 1);
        }
    }
}

/* 等 worker 把当前这轮做完（"应用"按钮的进度语义） */
void guard_flush(struct context* ptr_ctx, DWORD timeout_ms) {    DWORD start;
    if (ptr_ctx == NULL || ptr_ctx->guard.worker == NULL || ptr_ctx->guard.idle == NULL) return;
    guard_tick(ptr_ctx);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    start = GetTickCount();
    for (;;) {
        bool pending;
        DWORD elapsed, remaining;

        EnterCriticalSection(&ptr_ctx->guard.lock);
        pending = guard_has_pending_locked(ptr_ctx) ||
                  (InterlockedCompareExchange(&ptr_ctx->guard.busy, 0, 0) != 0);
        if (pending) {
            ResetEvent(ptr_ctx->guard.idle);
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);

        if (!pending) break;
        elapsed = GetTickCount() - start;
        if (elapsed >= timeout_ms) break;
        remaining = timeout_ms - elapsed;
        if (WaitForSingleObject(ptr_ctx->guard.idle, remaining) == WAIT_TIMEOUT) break;
    }
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

bool guard_init(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) return false;
    if (ptr_ctx->guard.worker != NULL) return true;

    /* 注意：guard.lock 由 main.c 在 config_load 前初始化，并在 clean_context 后释放。 */
    InterlockedExchange(&ptr_ctx->guard.stop, 0);
    ptr_ctx->guard.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    ptr_ctx->guard.idle = CreateEventW(NULL, TRUE, TRUE, NULL);
    if (ptr_ctx->guard.wake == NULL || ptr_ctx->guard.idle == NULL) {
        if (ptr_ctx->guard.wake != NULL) { CloseHandle(ptr_ctx->guard.wake); ptr_ctx->guard.wake = NULL; }
        if (ptr_ctx->guard.idle != NULL) { CloseHandle(ptr_ctx->guard.idle); ptr_ctx->guard.idle = NULL; }
        return false;
    }
    ptr_ctx->guard.worker = CreateThread(NULL, 0, guard_worker_proc, ptr_ctx, 0, NULL);
    if (ptr_ctx->guard.worker == NULL) {
        CloseHandle(ptr_ctx->guard.wake); ptr_ctx->guard.wake = NULL;
        CloseHandle(ptr_ctx->guard.idle); ptr_ctx->guard.idle = NULL;
        return false;
    }
    ptr_ctx->guard.timer = SetTimer(NULL, GUARD_TIMER_ID, GUARD_TICK_MS, guard_timer_proc);
    return true;
}

void guard_shutdown(struct context* ptr_ctx) {
    DWORD release_pids[GUARD_MAX_PIDS + 1];
    HWND release_hwnds[GUARD_MAX_PIDS + 1];
    int release_n = 0;
    if (ptr_ctx == NULL) return;

    if (ptr_ctx->guard.timer != 0) {
        KillTimer(NULL, GUARD_TIMER_ID);
        ptr_ctx->guard.timer = 0;
    }
    InterlockedExchange(&ptr_ctx->guard.stop, 1);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    if (ptr_ctx->guard.worker != NULL) {
        /* 注入最长可能卡在 WaitForSingleObject(10s)，给它足够时间自己收尾；
           真超时就不关句柄了：进程马上退出，泄漏比"关掉还在用的句柄"安全 */
        if (WaitForSingleObject(ptr_ctx->guard.worker, 15000) == WAIT_OBJECT_0) {
            CloseHandle(ptr_ctx->guard.worker);
            ptr_ctx->guard.worker = NULL;
            if (ptr_ctx->guard.wake != NULL) { CloseHandle(ptr_ctx->guard.wake); ptr_ctx->guard.wake = NULL; }
            if (ptr_ctx->guard.idle != NULL) { CloseHandle(ptr_ctx->guard.idle); ptr_ctx->guard.idle = NULL; }
        }
    }

    if (ptr_ctx->guard.worker == NULL) {
        int i;
        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (ptr_ctx->guard.target_hwnd != NULL && ptr_ctx->guard.target_pid != 0) {
            release_pids[release_n] = ptr_ctx->guard.target_pid;
            release_hwnds[release_n] = ptr_ctx->guard.target_hwnd;
            release_n++;
        }
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
            if (s->pid == 0 || s->hwnd == NULL) continue;
            bool dup = false;
            for (int j = 0; j < release_n; j++) {
                if (release_pids[j] == s->pid && release_hwnds[j] == s->hwnd) { dup = true; break; }
            }
            if (!dup) {
                release_pids[release_n] = s->pid;
                release_hwnds[release_n] = s->hwnd;
                release_n++;
            }
        }
        ptr_ctx->guard.armed = false;
        ptr_ctx->guard.target_hwnd = NULL;
        ptr_ctx->guard.target_pid = 0;
        ptr_ctx->guard.target_want = 0;
        ptr_ctx->guard.target_exe[0] = L'\0';
        ptr_ctx->guard.count = 0;
        ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
        ZeroMemory(ptr_ctx->guard.pids, sizeof(ptr_ctx->guard.pids));
        LeaveCriticalSection(&ptr_ctx->guard.lock);

        /* 退出时同步撤销唯一目标（以及尚未处理完的旧目标释放），
           shellcode 回退路径没有载荷守护，不能让窗口停在受保护状态。 */
        for (i = 0; i < release_n; i++) {
            if (release_hwnds[i] != NULL && IsWindow(release_hwnds[i]) &&
                release_pids[i] != 0 && release_pids[i] != GetCurrentProcessId()) {
                do_inject_anti_capture(release_pids[i], release_hwnds[i], WDA_NONE,
                                       &ptr_ctx->inject_ctx, NULL);
            }
        }
    }
    else {
        /* worker 未停下：不要在它背后并发注入，避免撤销后又被贴回 WDA */
        ptr_ctx->guard.armed = false;
        ptr_ctx->guard.target_hwnd = NULL;
        ptr_ctx->guard.target_pid = 0;
        ptr_ctx->guard.target_want = 0;
    }
}
