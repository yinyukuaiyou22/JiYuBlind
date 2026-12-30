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

/* 最后一个名单窗口意外关闭：与用户主动停止区分，供面板/托盘持续显示“已无保护窗口”。
   仅在 guard_tick 检测到关闭且名单清空时置位，用户停止/重新应用/关闭程序时清除。 */
static bool g_last_target_gone = false;
static DWORD g_last_gone_event_id = 0;

/* 错误 8 降级气泡按“同一持续失败 episode”只提醒一次；出现成功结果且全局无失败后复位。 */
static bool g_degraded_balloon_alerted = false;

static void guard_scope_clear_locked(struct guard_ctx* g);
static void guard_scope_evaluate(struct context* ptr_ctx);

static DWORD guard_affinity(struct context* ptr_ctx) {
    return (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, g_f_d) != 0) ? WDA_EXCLUDEFROMCAPTURE : WDA_MONITOR;
}

static bool guard_is_system_class(const wchar_t* cls) {
    if (cls == NULL) return false;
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

static bool guard_is_system_window(struct context* ptr_ctx, HWND hwnd) {
    wchar_t cls[64] = { 0 };
    if (hwnd == NULL) return true;
    if (hwnd == ptr_ctx->window_hwnd || hwnd == ptr_ctx->panel_ctx.panel_hwnd) return true;
    if (decoy_is_own_window(ptr_ctx, hwnd)) return true;
    GetClassNameW(hwnd, cls, 64);
    return guard_is_system_class(cls);
}

/* 纯几何判定：比较窗口与所在显示器的物理像素矩形（副屏在左侧时为负坐标）。
   最大化（zoomed）优先判为 MAXIMIZED，避免自动隐藏任务栏时把最大化误判成全屏。 */
int guard_classify_window_rect(const RECT* win, const RECT* monitor,
                               bool zoomed, bool rect_ok, bool monitor_ok) {
    const LONG tol = 2;
    if (win == NULL || monitor == NULL || !rect_ok || !monitor_ok) return GUARD_DISPLAY_UNKNOWN;
    if (monitor->right <= monitor->left || monitor->bottom <= monitor->top) return GUARD_DISPLAY_UNKNOWN;
    if (zoomed) return GUARD_DISPLAY_MAXIMIZED;
    if (win->left <= monitor->left + tol && win->top <= monitor->top + tol &&
        win->right >= monitor->right - tol && win->bottom >= monitor->bottom - tol)
        return GUARD_DISPLAY_FULLSCREEN;
    return GUARD_DISPLAY_NORMAL;
}

int guard_window_display_mode(HWND hwnd) {
    struct guard_window_probe p;
    if (hwnd == NULL || !guard_plat_probe_window(hwnd, &p)) return GUARD_DISPLAY_UNKNOWN;
    if (p.iconic) return GUARD_DISPLAY_NORMAL;
    if (!p.rect_ok || !p.monitor_ok) return GUARD_DISPLAY_UNKNOWN;
    return guard_classify_window_rect(&p.rect, &p.monitor_rect, p.zoomed, p.rect_ok, p.monitor_ok);
}

void guard_scope_format_text(int kind, int ok_count, wchar_t* out, size_t cap) {
    if (out == NULL || cap == 0) return;
    if (kind == GUARD_SCOPE_UNJOINED_FULLSCREEN) {
        StringCchCopyW(out, cap, L"全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。");
    }
    else if (kind == GUARD_SCOPE_ORIGINAL_CLOSED) {
        if (ok_count > 0) {
            StringCchPrintfW(out, cap,
                L"原窗口已关闭。请核对全屏窗口。其余已应用 %d 个窗口仍受保护。", ok_count);
        }
        else {
            StringCchCopyW(out, cap, L"原窗口已关闭。请核对全屏窗口。");
        }
    }
    else if (kind == GUARD_SCOPE_UNCERTAIN) {
        StringCchCopyW(out, cap, L"全屏待确认。请核对当前窗口。");
    }
    else if (kind == GUARD_SCOPE_NO_WINDOWS) {
        StringCchCopyW(out, cap,
            L"已无保护窗口：最后一个受保护窗口已关闭，保护已停止。请刷新列表后重新选择窗口并点击应用。");
    }
    else {
        out[0] = L'\0';
    }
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

static bool guard_entry_exists_locked(struct context* ptr_ctx, HWND hwnd) {
    int i;
    if (ptr_ctx == NULL || hwnd == NULL) return false;
    for (i = 0; i < ptr_ctx->guard.count; i++) {
        if (ptr_ctx->guard.entries[i].hwnd == hwnd) return true;
    }
    return false;
}

static int guard_entry_index_locked(struct context* ptr_ctx, HWND hwnd) {
    int i;
    if (ptr_ctx == NULL || hwnd == NULL) return -1;
    for (i = 0; i < ptr_ctx->guard.count; i++) {
        if (ptr_ctx->guard.entries[i].hwnd == hwnd) return i;
    }
    return -1;
}

static struct guard_pid_state* guard_find_slot_locked(struct context* ptr_ctx, DWORD pid, HWND hwnd) {
    int i;
    if (ptr_ctx == NULL || hwnd == NULL) return NULL;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].hwnd == hwnd && ptr_ctx->guard.pids[i].pid == pid) {
            return &ptr_ctx->guard.pids[i];
        }
    }
    return NULL;
}

static void guard_forget_slot_locked(struct context* ptr_ctx, DWORD pid, HWND hwnd) {
    int i;
    if (ptr_ctx == NULL || hwnd == NULL) return;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].hwnd == hwnd &&
            (pid == 0 || ptr_ctx->guard.pids[i].pid == pid)) {
            ZeroMemory(&ptr_ctx->guard.pids[i], sizeof(ptr_ctx->guard.pids[i]));
        }
    }
}

static struct guard_pid_state* guard_find_or_alloc_slot_locked(struct context* ptr_ctx, DWORD pid, HWND hwnd) {
    int i;
    struct guard_pid_state* slot = guard_find_slot_locked(ptr_ctx, pid, hwnd);
    if (slot != NULL) return slot;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].pid == 0) {
            slot = &ptr_ctx->guard.pids[i];
            ZeroMemory(slot, sizeof(*slot));
            slot->pid = pid;
            slot->hwnd = hwnd;
            return slot;
        }
    }
    slot = &ptr_ctx->guard.pids[0];
    for (i = 1; i < GUARD_MAX_PIDS; i++) {
        if (ptr_ctx->guard.pids[i].last_ok < slot->last_ok) slot = &ptr_ctx->guard.pids[i];
    }
    ZeroMemory(slot, sizeof(*slot));
    slot->pid = pid;
    slot->hwnd = hwnd;
    return slot;
}

static void guard_queue_job_locked(struct context* ptr_ctx, DWORD pid, HWND hwnd, DWORD want) {
    struct guard_pid_state* slot;
    if (pid == 0 || hwnd == NULL) return;
    slot = guard_find_or_alloc_slot_locked(ptr_ctx, pid, hwnd);
    slot->pid = pid;
    slot->hwnd = hwnd;
    slot->want = want;
    slot->ok = false;
    slot->pending = 1;
    slot->last_try = 0;
    slot->last_err = 0;
    slot->generation = ptr_ctx->guard.generation;
    slot->job_seq = ++ptr_ctx->guard.job_counter;
}

static void guard_run_pending(struct context* ptr_ctx) {
    int i;
    for (i = 0; i < GUARD_MAX_PIDS; i++) {
        struct guard_pid_state job;
        bool has = false;
        bool run = true;

        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (ptr_ctx->guard.pids[i].pending && ptr_ctx->guard.pids[i].hwnd != NULL) {
            ptr_ctx->guard.pids[i].pending = 0;
            job = ptr_ctx->guard.pids[i];
            has = true;
            /* 停止全部/单项移除后，旧代次的“应用保护”作业不得再注入。 */
            if (job.want != WDA_NONE &&
                (job.generation != ptr_ctx->guard.generation ||
                 !guard_entry_exists_locked(ptr_ctx, job.hwnd))) {
                run = false;
            }
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        if (!has) continue;
        if (!run) continue;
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
            {
                struct guard_pid_state* slot = guard_find_slot_locked(ptr_ctx, job.pid, job.hwnd);
                bool stale = job.generation != ptr_ctx->guard.generation ||
                             slot == NULL || slot->job_seq != job.job_seq;
                if (slot != NULL && !stale) {
                    bool release_slot = (job.want == WDA_NONE &&
                        !guard_entry_exists_locked(ptr_ctx, job.hwnd));
                    slot->ok = ok;
                    slot->last_try = GetTickCount();
                    slot->last_err = ok ? 0 : err;
                    if (ok) {
                        slot->last_ok = slot->last_try;
                    }
                    if (release_slot) {
                        ZeroMemory(slot, sizeof(*slot));
                    }
                }
            }
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            if (job.generation != ptr_ctx->guard.generation) continue; /* 迟到结果不进入状态/提示 */
            /* 只在失败状态变化/错误码变化时记一条降级事件，避免每 15 秒刷屏 */
            if (!ok && job.want != WDA_NONE && (!job.ok || job.last_err != err)) {
                tel_event(TEL_LVL_WARN, "guard.degraded", img,
                          err == 8 ? "wda_error_8" : "affinity_failed",
                          (long)job.pid, (long)job.want, (long)err);
                /* U5：同一持续失败 episode 只提醒一次；失败解除（全部成功且无处理中）后复位，
                   再次出现允许重新提醒。不再按 5 分钟周期重复弹窗。 */
                if (err == 8 && !g_degraded_balloon_alerted) {
                    wchar_t wimg[64] = { 0 };
                    g_degraded_balloon_alerted = true;
                    MultiByteToWideChar(CP_UTF8, 0, img, -1, wimg,
                                        (int)(sizeof(wimg) / sizeof(wimg[0])) - 1);
                    wchar_t msg[256];
                    StringCchPrintfW(msg, sizeof(msg) / sizeof(msg[0]),
                        L"有窗口无法防录屏：%ls（分层窗口，错误 8）；可在控制面板查看原因并重试。",
                        wimg[0] ? wimg : L"未知程序");
                    notify_balloon_async(ptr_ctx, L"JiYuBlind - 保护降级", msg, NIIF_WARNING);
                }
                notify_refresh_status_async(ptr_ctx);
            }
            else if (ok && job.want != WDA_NONE) {
                struct guard_status_snapshot ok_st;
                ZeroMemory(&ok_st, sizeof(ok_st));
                guard_get_status(ptr_ctx, &ok_st);
                if (ok_st.fail == 0 && ok_st.pending == 0) {
                    g_degraded_balloon_alerted = false;
                }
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

/* 请求把某个目标 HWND 对齐到 want；同一目标 GUARD_PID_RECHECK_MS 内不重复下发 */
static void guard_request_pid(struct context* ptr_ctx, DWORD pid, HWND hwnd, DWORD want, bool force) {
    struct guard_pid_state* slot = NULL;
    DWORD now = GetTickCount();

    if (pid == 0 || hwnd == NULL) return;
    if (pid == GetCurrentProcessId()) return;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    slot = guard_find_or_alloc_slot_locked(ptr_ctx, pid, hwnd);
    slot->pid = pid;
    slot->hwnd = hwnd;
    if (!force) {
        if (slot->ok && slot->want == want && (now - slot->last_ok) < GUARD_PID_RECHECK_MS) {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return;
        }
        if (!slot->ok && slot->last_try != 0 && (now - slot->last_try) < GUARD_PID_RETRY_MS) {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return;
        }
    }
    slot->want = want;
    slot->pending = 1;
    slot->generation = ptr_ctx->guard.generation;
    slot->job_seq = ++ptr_ctx->guard.job_counter;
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
        if (ptr_ctx->guard.entries[i].hwnd == hwnd) {
            ptr_ctx->guard.entries[i] = fresh;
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

static bool guard_remove_entry_locked(struct context* ptr_ctx, HWND hwnd) {
    int idx;
    if (ptr_ctx == NULL || hwnd == NULL) return false;
    idx = guard_entry_index_locked(ptr_ctx, hwnd);
    if (idx < 0) return false;
    for (int i = idx; i + 1 < ptr_ctx->guard.count; i++) {
        ptr_ctx->guard.entries[i] = ptr_ctx->guard.entries[i + 1];
    }
    ptr_ctx->guard.count--;
    if (ptr_ctx->guard.count > 0) {
        ZeroMemory(&ptr_ctx->guard.entries[ptr_ctx->guard.count],
                   sizeof(ptr_ctx->guard.entries[0]));
    }
    if (ptr_ctx->guard.count == 0) {
        ptr_ctx->guard.armed = false;
    }
    return true;
}

static void guard_release_target_locked(struct context* ptr_ctx, HWND hwnd, DWORD pid) {
    if (ptr_ctx == NULL || hwnd == NULL) return;
    if (pid != 0 && IsWindow(hwnd)) {
        guard_queue_job_locked(ptr_ctx, pid, hwnd, WDA_NONE);
    }
    else {
        guard_forget_slot_locked(ptr_ctx, pid, hwnd);
    }
}

bool guard_arm_window(struct context* ptr_ctx, HWND target_hwnd) {
    DWORD pid = 0;
    struct guard_entry fresh;
    HWND target;
    int idx;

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
    idx = guard_entry_index_locked(ptr_ctx, target);
    if (idx >= 0) {
        ptr_ctx->guard.entries[idx] = fresh;
    }
    else {
        if (ptr_ctx->guard.count >= GUARD_MAX_ENTRIES) {
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            return false;
        }
        ptr_ctx->guard.entries[ptr_ctx->guard.count++] = fresh;
    }
    ptr_ctx->guard.armed = true;
    ptr_ctx->guard.last_force = GetTickCount();
    guard_queue_job_locked(ptr_ctx, pid, target, WDA_EXCLUDEFROMCAPTURE);
    if (ptr_ctx->guard.scope.has_closed && fresh.exe[0] != L'\0' &&
        _wcsicmp(ptr_ctx->guard.scope.closed_exe, fresh.exe) == 0) {
        ptr_ctx->guard.scope.has_closed = false;
        ptr_ctx->guard.scope.closed_hwnd = NULL;
        ptr_ctx->guard.scope.closed_exe[0] = L'\0';
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    /* 新的应用会话开始：清除“最后目标消失”标记与降级提醒 episode。 */
    g_last_target_gone = false;
    g_degraded_balloon_alerted = false;

    tel_event(TEL_LVL_INFO, "guard.apply", "", idx >= 0 ? "refreshed target" : "added target",
              (long)pid, (long)ptr_ctx->guard.count, 0);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    guard_scope_evaluate(ptr_ctx);
    notify_refresh_status_async(ptr_ctx);
    safety_update_power(ptr_ctx);
    return true;
}

bool guard_disarm_window(struct context* ptr_ctx, HWND target_hwnd) {
    DWORD old_pid = 0;
    bool was_active = false;
    bool scope_changed = false;
    wchar_t old_exe[MAX_PATH] = { 0 };
    if (ptr_ctx == NULL) return false;
    if (target_hwnd == NULL) return false;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    {
        int idx = guard_entry_index_locked(ptr_ctx, target_hwnd);
        if (idx >= 0) {
            old_pid = ptr_ctx->guard.entries[idx].pid;
            StringCchCopyW(old_exe, ARRAYSIZE(old_exe), ptr_ctx->guard.entries[idx].exe);
            was_active = true;
            guard_remove_entry_locked(ptr_ctx, target_hwnd);
            guard_release_target_locked(ptr_ctx, target_hwnd, old_pid);
        }
        ptr_ctx->guard.dirty = 0;
        /* 用户取消单项：清除与该窗口对应的待确认状态，不因后续切换自动恢复。 */
        if (ptr_ctx->guard.scope.has_closed && old_exe[0] != L'\0' &&
            _wcsicmp(ptr_ctx->guard.scope.closed_exe, old_exe) == 0) {
            ptr_ctx->guard.scope.has_closed = false;
            ptr_ctx->guard.scope.closed_hwnd = NULL;
            ptr_ctx->guard.scope.closed_exe[0] = L'\0';
            scope_changed = true;
        }
        if (ptr_ctx->guard.scope.active &&
            (ptr_ctx->guard.scope.source_hwnd == target_hwnd ||
             ptr_ctx->guard.scope.candidate_hwnd == target_hwnd)) {
            ptr_ctx->guard.scope.kind = GUARD_SCOPE_NONE;
            ptr_ctx->guard.scope.active = false;
            ptr_ctx->guard.scope.candidate_hwnd = NULL;
            ptr_ctx->guard.scope.source_hwnd = NULL;
            scope_changed = true;
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    /* 用户主动取消单项：若此前是“最后目标意外消失”状态，以用户操作为准清除。 */
    g_last_target_gone = false;
    g_degraded_balloon_alerted = false;

    if (was_active) {
        tel_event(TEL_LVL_INFO, "guard.stop", "", "removed target", (long)old_pid, 0, 0);
        if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
        if (!scope_changed) guard_scope_evaluate(ptr_ctx);
        notify_refresh_status_async(ptr_ctx);
        safety_update_power(ptr_ctx);
    }
    return true;
}

bool guard_disarm_all(struct context* ptr_ctx) {
    bool was_active = false;
    int removed = 0;
    if (ptr_ctx == NULL) return false;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    was_active = ptr_ctx->guard.armed || ptr_ctx->guard.count > 0;
    removed = ptr_ctx->guard.count;
    for (int i = 0; i < ptr_ctx->guard.count; i++) {
        struct guard_entry* e = &ptr_ctx->guard.entries[i];
        guard_release_target_locked(ptr_ctx, e->hwnd, e->pid);
    }
    ptr_ctx->guard.count = 0;
    ptr_ctx->guard.armed = false;
    ptr_ctx->guard.generation++;
    guard_scope_clear_locked(&ptr_ctx->guard);
    ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
    ptr_ctx->guard.dirty = 0;
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    /* 用户主动停止全部：清除“最后目标意外消失”标记，停止后不得再显示已无保护窗口。 */
    g_last_target_gone = false;
    g_degraded_balloon_alerted = false;

    if (was_active) {
        tel_event(TEL_LVL_INFO, "guard.stop", "", "stopped all targets", removed, 0, 0);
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
    armed = ptr_ctx->guard.armed && ptr_ctx->guard.count > 0;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return armed;
}

int guard_target_count(struct context* ptr_ctx) {
    int n;
    if (ptr_ctx == NULL) return 0;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    n = ptr_ctx->guard.armed ? ptr_ctx->guard.count : 0;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return n;
}

bool guard_is_target_armed(struct context* ptr_ctx, HWND target_hwnd) {
    bool found = false;
    if (ptr_ctx == NULL || target_hwnd == NULL) return false;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    found = ptr_ctx->guard.armed && guard_entry_index_locked(ptr_ctx, target_hwnd) >= 0;
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return found;
}

HWND guard_target_hwnd(struct context* ptr_ctx) {
    HWND hwnd = NULL;
    if (ptr_ctx == NULL) return NULL;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    if (ptr_ctx->guard.armed && ptr_ctx->guard.count > 0) {
        hwnd = ptr_ctx->guard.entries[0].hwnd;
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    return hwnd;
}

void guard_get_target_status(struct context* ptr_ctx, HWND target_hwnd,
                             struct guard_status_snapshot* out) {
    DWORD fail_pid = 0;
    if (out == NULL) return;
    ZeroMemory(out, sizeof(*out));
    if (ptr_ctx == NULL || target_hwnd == NULL) return;

    EnterCriticalSection(&ptr_ctx->guard.lock);
    if (ptr_ctx->guard.armed && guard_entry_index_locked(ptr_ctx, target_hwnd) >= 0 &&
        IsWindow(target_hwnd)) {
        int idx = guard_entry_index_locked(ptr_ctx, target_hwnd);
        DWORD pid = ptr_ctx->guard.entries[idx].pid;
        struct guard_pid_state* s = guard_find_slot_locked(ptr_ctx, pid, target_hwnd);
        out->active = 1;
        if (s == NULL || s->pending || (!s->ok && s->last_try == 0)) {
            out->pending = 1;
        }
        else if (s->ok && s->want == WDA_EXCLUDEFROMCAPTURE) {
            out->ok = 1;
        }
        else {
            out->fail = 1;
            out->degraded_err = s->last_err;
            fail_pid = s->pid;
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

/* ------------------------------------------------------------------ */
/* 全屏范围检测（仅在已启用保护时运行）                                  */
/* ------------------------------------------------------------------ */

struct guard_scope_item {
    HWND hwnd;
    DWORD pid;
    wchar_t exe[MAX_PATH];
    wchar_t title[256];
    int mode;
};

struct guard_scope_listed {
    HWND hwnd;
    DWORD pid;
    wchar_t exe[MAX_PATH];
    wchar_t title[256];
    int mode;
    bool unknown;
};

struct guard_scope_scan {
    struct context* ptr_ctx;
    const struct guard_entry* entries;
    int entry_count;
    bool has_closed;
    wchar_t closed_exe[MAX_PATH];
    struct guard_scope_item items[GUARD_MAX_ENTRIES];
    int count;
    bool overflow;
};

static bool guard_scope_scan_cb(const struct guard_window_probe* p, void* user) {
    struct guard_scope_scan* scan = (struct guard_scope_scan*)user;
    bool relevant = false;
    if (scan == NULL || p == NULL || !p->valid) return true;
    if (p->pid == 0 || p->pid == GetCurrentProcessId() || is_unsafe_process_pid(p->pid)) return true;
    if (guard_is_system_class(p->cls)) return true;
    if (scan->ptr_ctx != NULL &&
        (p->hwnd == scan->ptr_ctx->window_hwnd || p->hwnd == scan->ptr_ctx->panel_ctx.panel_hwnd)) return true;
    for (int i = 0; i < scan->entry_count; i++) {
        if (scan->entries[i].hwnd == p->hwnd) return true;
    }
    if (scan->has_closed && p->exe[0] != L'\0' && _wcsicmp(p->exe, scan->closed_exe) == 0) relevant = true;
    for (int i = 0; !relevant && i < scan->entry_count; i++) {
        if (p->exe[0] != L'\0' && _wcsicmp(p->exe, scan->entries[i].exe) == 0) relevant = true;
    }
    if (!relevant) return true;
    if (scan->count >= GUARD_MAX_ENTRIES) {
        scan->overflow = true;
        return true;
    }
    {
        struct guard_scope_item* item = &scan->items[scan->count++];
        ZeroMemory(item, sizeof(*item));
        item->hwnd = p->hwnd;
        item->pid = p->pid;
        StringCchCopyW(item->exe, ARRAYSIZE(item->exe), p->exe);
        StringCchCopyW(item->title, ARRAYSIZE(item->title), p->title);
        item->mode = p->iconic ? GUARD_DISPLAY_NORMAL
                               : guard_classify_window_rect(&p->rect, &p->monitor_rect, p->zoomed,
                                                             p->rect_ok, p->monitor_ok);
    }
    return true;
}

static void guard_scope_clear_locked(struct guard_ctx* g) {
    g->scope.kind = GUARD_SCOPE_NONE;
    g->scope.active = false;
    g->scope.candidate_hwnd = NULL;
    g->scope.source_hwnd = NULL;
    g->scope.has_closed = false;
    g->scope.closed_hwnd = NULL;
    g->scope.closed_exe[0] = L'\0';
    g->scope.closed_tick = 0;
}

void guard_scope_clear(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    guard_scope_clear_locked(&ptr_ctx->guard);
    LeaveCriticalSection(&ptr_ctx->guard.lock);
}

void guard_get_scope_status(struct context* ptr_ctx, struct guard_scope_snapshot* out) {
    if (out == NULL) return;
    ZeroMemory(out, sizeof(*out));
    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    if (ptr_ctx->guard.scope.active) {
        out->kind = ptr_ctx->guard.scope.kind;
        out->candidate_hwnd = ptr_ctx->guard.scope.candidate_hwnd;
        out->source_hwnd = ptr_ctx->guard.scope.source_hwnd;
        out->event_id = ptr_ctx->guard.scope.event_id;
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    /* 最后一个目标意外消失后 guard 已 disarm，scope 会被清空；用文件级标记
       向面板/托盘持续提供“已无保护窗口”，直到用户主动停止或重新应用。 */
    if (out->kind == GUARD_SCOPE_NONE && !ptr_ctx->guard.armed && g_last_target_gone) {
        out->kind = GUARD_SCOPE_NO_WINDOWS;
        out->event_id = g_last_gone_event_id;
    }
}

static int guard_scope_count_same_exe(const struct guard_entry* entries, int n, const wchar_t* exe) {
    int c = 0;
    if (exe == NULL || exe[0] == L'\0') return 0;
    for (int i = 0; i < n; i++) {
        if (_wcsicmp(entries[i].exe, exe) == 0) c++;
    }
    return c;
}

/* 对当前名单做一次全屏范围判定：只报告有依据的关系，其余保持或交给用户核对。 */
static void guard_scope_evaluate(struct context* ptr_ctx) {
    struct guard_entry entries[GUARD_MAX_ENTRIES];
    int n = 0;
    bool armed = false;
    bool has_closed = false;
    wchar_t closed_exe[MAX_PATH] = { 0 };
    HWND closed_hwnd = NULL;
    struct guard_scope_listed listed[GUARD_MAX_ENTRIES];
    struct guard_scope_scan scan;
    int next_kind = GUARD_SCOPE_NONE;
    HWND next_cand = NULL;
    HWND next_src = NULL;

    if (ptr_ctx == NULL) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    armed = ptr_ctx->guard.armed;
    n = ptr_ctx->guard.count;
    if (n > GUARD_MAX_ENTRIES) n = GUARD_MAX_ENTRIES;
    for (int i = 0; i < n; i++) entries[i] = ptr_ctx->guard.entries[i];
    has_closed = ptr_ctx->guard.scope.has_closed;
    StringCchCopyW(closed_exe, ARRAYSIZE(closed_exe), ptr_ctx->guard.scope.closed_exe);
    closed_hwnd = ptr_ctx->guard.scope.closed_hwnd;
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    if (!armed || n == 0) {
        EnterCriticalSection(&ptr_ctx->guard.lock);
        if (ptr_ctx->guard.scope.active || ptr_ctx->guard.scope.kind != GUARD_SCOPE_NONE) {
            ptr_ctx->guard.scope.kind = GUARD_SCOPE_NONE;
            ptr_ctx->guard.scope.active = false;
            ptr_ctx->guard.scope.candidate_hwnd = NULL;
            ptr_ctx->guard.scope.source_hwnd = NULL;
        }
        if (!armed) guard_scope_clear_locked(&ptr_ctx->guard);
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        return;
    }

    ZeroMemory(listed, sizeof(listed));
    for (int i = 0; i < n; i++) {
        struct guard_window_probe p;
        listed[i].hwnd = entries[i].hwnd;
        listed[i].pid = entries[i].pid;
        StringCchCopyW(listed[i].exe, ARRAYSIZE(listed[i].exe), entries[i].exe);
        listed[i].title[0] = L'\0';
        listed[i].mode = GUARD_DISPLAY_UNKNOWN;
        if (guard_plat_probe_window(entries[i].hwnd, &p)) {
            StringCchCopyW(listed[i].exe, ARRAYSIZE(listed[i].exe), p.exe[0] ? p.exe : entries[i].exe);
            StringCchCopyW(listed[i].title, ARRAYSIZE(listed[i].title), p.title);
            if (p.iconic) listed[i].mode = GUARD_DISPLAY_NORMAL;
            else if (!p.rect_ok || !p.monitor_ok) listed[i].mode = GUARD_DISPLAY_UNKNOWN;
            else listed[i].mode = guard_classify_window_rect(&p.rect, &p.monitor_rect, p.zoomed,
                                                             p.rect_ok, p.monitor_ok);
        }
        if (listed[i].mode == GUARD_DISPLAY_UNKNOWN) listed[i].unknown = true;
    }

    ZeroMemory(&scan, sizeof(scan));
    scan.ptr_ctx = ptr_ctx;
    scan.entries = entries;
    scan.entry_count = n;
    scan.has_closed = has_closed;
    StringCchCopyW(scan.closed_exe, ARRAYSIZE(scan.closed_exe), closed_exe);
    guard_plat_enum_probes(guard_scope_scan_cb, &scan);

    /* 1) 名单窗口所在显示器信息不可用：不猜测归属。 */
    for (int i = 0; i < n; i++) {
        if (listed[i].unknown) {
            next_kind = GUARD_SCOPE_UNCERTAIN;
            next_src = listed[i].hwnd;
            break;
        }
    }

    /* 2) 原窗口已关闭：只有确实存在同应用全屏窗口证据时才提示核对全屏。
          U4：普通窗口关闭、现场没有全屏窗口时属于正常关窗，不得误报“请核对全屏窗口”。 */
    if (next_kind == GUARD_SCOPE_NONE && has_closed) {
        int closed_matches = 0;
        int closed_fullscreen = 0;
        HWND only = NULL;
        HWND full_cand = NULL;
        for (int i = 0; i < scan.count; i++) {
            if (scan.items[i].exe[0] != L'\0' && _wcsicmp(scan.items[i].exe, closed_exe) == 0 &&
                scan.items[i].hwnd != closed_hwnd) {
                closed_matches++;
                if (only == NULL) only = scan.items[i].hwnd;
                if (scan.items[i].mode == GUARD_DISPLAY_FULLSCREEN) {
                    closed_fullscreen++;
                    if (full_cand == NULL) full_cand = scan.items[i].hwnd;
                }
            }
        }
        next_src = closed_hwnd;
        if (closed_fullscreen > 0 || (scan.overflow && closed_matches > 0)) {
            if (closed_fullscreen == 1 && closed_matches == 1 && !scan.overflow) {
                next_kind = GUARD_SCOPE_ORIGINAL_CLOSED;
                next_cand = full_cand != NULL ? full_cand : only;
            }
            else {
                next_kind = GUARD_SCOPE_UNCERTAIN;
                next_cand = full_cand != NULL ? full_cand : only;
            }
        }
        /* 无全屏证据：保持 GUARD_SCOPE_NONE，由正常名单汇总/关窗计数表达结果。 */
    }

    /* 3) 名单中的原窗口仍在，但另一个同应用窗口全屏显示内容。 */
    if (next_kind == GUARD_SCOPE_NONE) {
        int full_count = 0;
        int full_idx = -1;
        for (int i = 0; i < scan.count; i++) {
            if (scan.items[i].mode != GUARD_DISPLAY_FULLSCREEN) continue;
            if (guard_scope_count_same_exe(entries, n, scan.items[i].exe) <= 0) continue;
            full_count++;
            if (full_idx < 0) full_idx = i;
        }
        if (full_count == 1) {
            const struct guard_scope_item* c = &scan.items[full_idx];
            int same_exe_listed = 0;
            HWND only_listed = NULL;
            int same_title = 0;
            for (int i = 0; i < n; i++) {
                if (_wcsicmp(listed[i].exe, c->exe) == 0) {
                    same_exe_listed++;
                    if (only_listed == NULL) only_listed = listed[i].hwnd;
                    if (c->title[0] != L'\0' && wcscmp(listed[i].title, c->title) == 0) same_title++;
                }
            }
            for (int i = 0; i < scan.count; i++) {
                if (scan.items[i].mode == GUARD_DISPLAY_FULLSCREEN &&
                    _wcsicmp(scan.items[i].exe, c->exe) == 0 &&
                    c->title[0] != L'\0' && wcscmp(scan.items[i].title, c->title) == 0) same_title++;
            }
            if (same_exe_listed == 1 && !scan.overflow && same_title < 3) {
                next_kind = GUARD_SCOPE_UNJOINED_FULLSCREEN;
                next_cand = c->hwnd;
                next_src = only_listed;
            }
            else {
                next_kind = GUARD_SCOPE_UNCERTAIN;
                next_cand = c->hwnd;
                next_src = only_listed;
            }
        }
        else if (full_count > 1 || (full_count > 0 && scan.overflow)) {
            next_kind = GUARD_SCOPE_UNCERTAIN;
            next_cand = scan.items[full_idx].hwnd;
            next_src = NULL;
        }
    }

    {
        bool became_inactive = false;
        bool new_event = false;
        int event_kind = GUARD_SCOPE_NONE;
        DWORD event_id = 0;
        int old_kind = GUARD_SCOPE_NONE;

        EnterCriticalSection(&ptr_ctx->guard.lock);
        old_kind = ptr_ctx->guard.scope.kind;
        if (next_kind == GUARD_SCOPE_NONE) {
            if (ptr_ctx->guard.scope.active || old_kind != GUARD_SCOPE_NONE) {
                ptr_ctx->guard.scope.kind = GUARD_SCOPE_NONE;
                ptr_ctx->guard.scope.active = false;
                ptr_ctx->guard.scope.candidate_hwnd = NULL;
                ptr_ctx->guard.scope.source_hwnd = NULL;
                became_inactive = true;
            }
        }
        else {
            bool same = ptr_ctx->guard.scope.active &&
                        ptr_ctx->guard.scope.kind == next_kind &&
                        ptr_ctx->guard.scope.candidate_hwnd == next_cand &&
                        ptr_ctx->guard.scope.source_hwnd == next_src;
            if (!same) {
                ptr_ctx->guard.scope.kind = next_kind;
                ptr_ctx->guard.scope.active = true;
                ptr_ctx->guard.scope.candidate_hwnd = next_cand;
                ptr_ctx->guard.scope.source_hwnd = next_src;
                ptr_ctx->guard.scope.event_id++;
                ptr_ctx->guard.scope.closed_tick = 0;
                new_event = true;
            }
            event_kind = ptr_ctx->guard.scope.kind;
            event_id = ptr_ctx->guard.scope.event_id;
        }
        LeaveCriticalSection(&ptr_ctx->guard.lock);

        if (new_event) {
            struct guard_status_snapshot st;
            wchar_t text[320];
            const char* code = event_kind == GUARD_SCOPE_UNJOINED_FULLSCREEN ? "unjoined_fullscreen"
                             : event_kind == GUARD_SCOPE_ORIGINAL_CLOSED ? "original_closed"
                             : "unconfirmed";
            ZeroMemory(&st, sizeof(st));
            guard_get_status(ptr_ctx, &st);
            guard_scope_format_text(event_kind, st.ok, text, ARRAYSIZE(text));
            tel_event(TEL_LVL_WARN, "guard.scope", "", code, (long)event_kind, (long)event_id, (long)st.ok);
            notify_balloon_async_force(ptr_ctx, L"JiYuBlind - 全屏范围提醒", text, NIIF_WARNING);
            notify_refresh_status_async(ptr_ctx);
        }
        else if (became_inactive) {
            tel_event(TEL_LVL_INFO, "guard.scope", "", "resolved", (long)old_kind, 0, 0);
            notify_refresh_status_async(ptr_ctx);
        }
    }
}

void guard_tick(struct context* ptr_ctx) {
    struct guard_entry snapshot[GUARD_MAX_ENTRIES];
    int n = 0;
    DWORD now;
    bool force = false;
    int lost_count = 0;
    bool lost_closed = false;
    bool lost_unsafe = false;

    if (ptr_ctx == NULL || !ptr_ctx->guard.armed) return;
    InterlockedExchange(&ptr_ctx->guard.dirty, 0);
    now = GetTickCount();
    InterlockedExchange(&ptr_ctx->guard.last_tick, (LONG)now);

    EnterCriticalSection(&ptr_ctx->guard.lock);
    n = ptr_ctx->guard.count;
    if (n > GUARD_MAX_ENTRIES) n = GUARD_MAX_ENTRIES;
    for (int i = 0; i < n; i++) snapshot[i] = ptr_ctx->guard.entries[i];
    if ((DWORD)(now - ptr_ctx->guard.last_force) >= GUARD_FORCE_MS) {
        ptr_ctx->guard.last_force = now;
        force = true;
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    for (int i = 0; i < n; i++) {
        HWND target = snapshot[i].hwnd;
        DWORD pid = snapshot[i].pid;
        DWORD real_pid = 0;
        bool lost = false;
        bool closed = false;
        bool unsafe = false;

        if (target == NULL || !IsWindow(target)) {
            lost = true;
            closed = true;
        }
        else {
            GetWindowThreadProcessId(target, &real_pid);
            if (real_pid == 0) {
                lost = true;
                closed = true;
            }
            else if (real_pid == GetCurrentProcessId() || is_unsafe_process_pid(real_pid)) {
                lost = true;
                unsafe = true;
            }
            else if (real_pid != pid) {
                EnterCriticalSection(&ptr_ctx->guard.lock);
                {
                    int idx = guard_entry_index_locked(ptr_ctx, target);
                    if (idx >= 0) ptr_ctx->guard.entries[idx].pid = real_pid;
                }
                guard_forget_slot_locked(ptr_ctx, pid, target);
                LeaveCriticalSection(&ptr_ctx->guard.lock);
                pid = real_pid;
            }
        }

        if (lost) {
            EnterCriticalSection(&ptr_ctx->guard.lock);
            if (guard_remove_entry_locked(ptr_ctx, target)) {
                if (unsafe && target != NULL && IsWindow(target)) {
                    guard_queue_job_locked(ptr_ctx, pid, target, WDA_NONE);
                }
                else {
                    guard_forget_slot_locked(ptr_ctx, pid, target);
                }
            }
            LeaveCriticalSection(&ptr_ctx->guard.lock);
            lost_count++;
            if (closed) {
                lost_closed = true;
                EnterCriticalSection(&ptr_ctx->guard.lock);
                ptr_ctx->guard.scope.has_closed = true;
                ptr_ctx->guard.scope.closed_hwnd = target;
                StringCchCopyW(ptr_ctx->guard.scope.closed_exe,
                               ARRAYSIZE(ptr_ctx->guard.scope.closed_exe), snapshot[i].exe);
                ptr_ctx->guard.scope.closed_tick = now;
                LeaveCriticalSection(&ptr_ctx->guard.lock);
            }
            if (unsafe) lost_unsafe = true;
            tel_event(TEL_LVL_WARN, "guard.target_closed", "",
                      unsafe ? "target window unavailable" : "target window closed",
                      (long)pid, 0, 0);
            continue;
        }
        guard_request_pid(ptr_ctx, pid, target, WDA_EXCLUDEFROMCAPTURE, force);
    }

    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (int i = 0; i < GUARD_MAX_PIDS; i++) {
        struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
        if (s->pid != 0 && s->want == WDA_NONE && !s->pending && s->last_try != 0 &&
            !guard_entry_exists_locked(ptr_ctx, s->hwnd)) {
            ZeroMemory(s, sizeof(*s));
        }
    }
    LeaveCriticalSection(&ptr_ctx->guard.lock);

    /* 每拍核对全屏范围；同一异常持续期间由事件编号保证只提醒一次。 */
    guard_scope_evaluate(ptr_ctx);

    if (lost_count > 0) {
        bool still_armed;
        int remain = 0;
        wchar_t balloon[256];
        EnterCriticalSection(&ptr_ctx->guard.lock);
        still_armed = ptr_ctx->guard.armed && ptr_ctx->guard.count > 0;
        remain = ptr_ctx->guard.count;
        LeaveCriticalSection(&ptr_ctx->guard.lock);
        if (still_armed) {
            /* 有剩余目标时：关闭事件由全屏范围状态合并提示一次；这里只处理不可保护的移除。 */
            if (!lost_closed) {
                StringCchPrintfW(balloon, ARRAYSIZE(balloon),
                    L"目标窗口已不可保护，已移除该窗口；其余 %d 个窗口继续保护。", remain);
                notify_balloon_async(ptr_ctx, L"JiYuBlind - 已移除窗口", balloon, NIIF_WARNING);
            }
            notify_refresh_status_async(ptr_ctx);
            safety_update_power(ptr_ctx);
        }
        else {
            if (lost_closed) {
                /* U4：最后一个目标意外消失，明确“已无保护窗口”，与用户主动停止区分。 */
                g_last_target_gone = true;
                g_last_gone_event_id++;
                StringCchCopyW(balloon, ARRAYSIZE(balloon),
                    L"已无保护窗口：最后一个目标窗口已关闭，保护已自动停止。可刷新列表后重新选择窗口应用。");
            }
            else if (lost_unsafe) {
                StringCchCopyW(balloon, ARRAYSIZE(balloon), L"目标窗口已不可保护，保护已自动停止。");
            }
            else {
                StringCchCopyW(balloon, ARRAYSIZE(balloon), L"目标窗口已不可用，保护已自动停止。");
            }
            notify_balloon_async(ptr_ctx, L"JiYuBlind - 保护已停止", balloon, NIIF_WARNING);
            notify_refresh_status_async(ptr_ctx);
            safety_update_power(ptr_ctx);
            return;
        }
    }

    if ((DWORD)(now - guard_last_summary) >= 60000) {
        struct guard_status_snapshot st;
        guard_last_summary = now;
        guard_get_status(ptr_ctx, &st);
        tel_event(st.fail > 0 ? TEL_LVL_WARN : TEL_LVL_INFO, "guard.summary", "",
                  st.fail > 0 ? "some windows not protected" : "targets protected",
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
    if (!on) return guard_disarm_all(ptr_ctx);
    /* 旧的白名单/全局自动应用已暂停；新流程必须明确传入目标 HWND。 */
    return false;
}

void guard_remove_all(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) return;
    guard_disarm_all(ptr_ctx);
}

void guard_force_reapply(struct context* ptr_ctx) {
    int count = 0;
    if (ptr_ctx == NULL || !ptr_ctx->guard.armed) return;
    EnterCriticalSection(&ptr_ctx->guard.lock);
    for (int i = 0; i < ptr_ctx->guard.count; i++) {
        struct guard_entry* e = &ptr_ctx->guard.entries[i];
        struct guard_pid_state* s = guard_find_or_alloc_slot_locked(ptr_ctx, e->pid, e->hwnd);
        s->ok = false;
        s->want = WDA_EXCLUDEFROMCAPTURE;
        s->pending = 1;
        s->last_try = 0;
        count++;
    }
    ptr_ctx->guard.last_force = GetTickCount();
    LeaveCriticalSection(&ptr_ctx->guard.lock);
    tel_event(TEL_LVL_INFO, "guard.rearm", "", "force reapply targets", count, 0, 0);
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
    if (ptr_ctx->guard.armed) {
        for (int i = 0; i < ptr_ctx->guard.count; i++) {
            struct guard_entry* e = &ptr_ctx->guard.entries[i];
            struct guard_pid_state* s;
            if (e->hwnd == NULL || !IsWindow(e->hwnd)) continue;
            out->active++;
            s = guard_find_slot_locked(ptr_ctx, e->pid, e->hwnd);
            if (s == NULL || s->pending || (!s->ok && s->last_try == 0)) {
                out->pending++;
            }
            else if (s->ok && s->want == WDA_EXCLUDEFROMCAPTURE) {
                out->ok++;
            }
            else {
                out->fail++;
                if (fail_pid == 0) {
                    fail_pid = s->pid;
                    out->degraded_err = s->last_err;
                }
            }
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
void guard_flush(struct context* ptr_ctx, DWORD timeout_ms) {
    DWORD start;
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
    DWORD release_pids[GUARD_MAX_ENTRIES + GUARD_MAX_PIDS + 1];
    HWND release_hwnds[GUARD_MAX_ENTRIES + GUARD_MAX_PIDS + 1];
    int release_n = 0;
    if (ptr_ctx == NULL) return;

    g_last_target_gone = false;
    g_degraded_balloon_alerted = false;

    if (ptr_ctx->guard.timer != 0) {
        KillTimer(NULL, GUARD_TIMER_ID);
        ptr_ctx->guard.timer = 0;
    }
    InterlockedExchange(&ptr_ctx->guard.stop, 1);
    if (ptr_ctx->guard.wake != NULL) SetEvent(ptr_ctx->guard.wake);
    if (ptr_ctx->guard.worker != NULL) {
        if (WaitForSingleObject(ptr_ctx->guard.worker, 15000) == WAIT_OBJECT_0) {
            CloseHandle(ptr_ctx->guard.worker);
            ptr_ctx->guard.worker = NULL;
            if (ptr_ctx->guard.wake != NULL) { CloseHandle(ptr_ctx->guard.wake); ptr_ctx->guard.wake = NULL; }
            if (ptr_ctx->guard.idle != NULL) { CloseHandle(ptr_ctx->guard.idle); ptr_ctx->guard.idle = NULL; }
        }
    }

    if (ptr_ctx->guard.worker == NULL) {
        int i, j;
        EnterCriticalSection(&ptr_ctx->guard.lock);
        for (i = 0; i < ptr_ctx->guard.count; i++) {
            struct guard_entry* e = &ptr_ctx->guard.entries[i];
            if (e->hwnd == NULL || e->pid == 0) continue;
            bool dup = false;
            for (j = 0; j < release_n; j++) {
                if (release_pids[j] == e->pid && release_hwnds[j] == e->hwnd) { dup = true; break; }
            }
            if (!dup && release_n < (int)(sizeof(release_pids) / sizeof(release_pids[0]))) {
                release_pids[release_n] = e->pid;
                release_hwnds[release_n] = e->hwnd;
                release_n++;
            }
        }
        for (i = 0; i < GUARD_MAX_PIDS; i++) {
            struct guard_pid_state* s = &ptr_ctx->guard.pids[i];
            if (s->pid == 0 || s->hwnd == NULL) continue;
            bool dup = false;
            for (j = 0; j < release_n; j++) {
                if (release_pids[j] == s->pid && release_hwnds[j] == s->hwnd) { dup = true; break; }
            }
            if (!dup && release_n < (int)(sizeof(release_pids) / sizeof(release_pids[0]))) {
                release_pids[release_n] = s->pid;
                release_hwnds[release_n] = s->hwnd;
                release_n++;
            }
        }
        ptr_ctx->guard.armed = false;
        ptr_ctx->guard.generation++;
        ptr_ctx->guard.count = 0;
        guard_scope_clear_locked(&ptr_ctx->guard);
        ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
        ZeroMemory(ptr_ctx->guard.pids, sizeof(ptr_ctx->guard.pids));
        LeaveCriticalSection(&ptr_ctx->guard.lock);

        for (i = 0; i < release_n; i++) {
            if (release_hwnds[i] != NULL && IsWindow(release_hwnds[i]) &&
                release_pids[i] != 0 && release_pids[i] != GetCurrentProcessId()) {
                do_inject_anti_capture(release_pids[i], release_hwnds[i], WDA_NONE,
                                       &ptr_ctx->inject_ctx, NULL);
            }
        }
    }
    else {
        EnterCriticalSection(&ptr_ctx->guard.lock);
        ptr_ctx->guard.armed = false;
        ptr_ctx->guard.generation++;
        ptr_ctx->guard.count = 0;
        guard_scope_clear_locked(&ptr_ctx->guard);
        ZeroMemory(ptr_ctx->guard.entries, sizeof(ptr_ctx->guard.entries));
        LeaveCriticalSection(&ptr_ctx->guard.lock);
    }
}
