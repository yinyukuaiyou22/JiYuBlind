// payload.c —— 注入到目标进程的载荷 DLL
//
// 为什么要有它：显示亲和性 API 有同进程限制（跨进程直接 ERROR_ACCESS_DENIED），
// 所以必须让"目标进程自己"执行调用。两种载体：
//   1) 本 DLL：LoadLibrary 注入后由宿主用 CreateRemoteThread 调导出函数 JybMaintain
//   2) shellcode：不落地文件的兜底路径（只能一次性设置，没有守护）
//
// 编译成两份：payload32.dll(x86) / payload64.dll(x64)，分别用于 32/64 位目标。
// 导出名用 payload.def 固定为无修饰的 JybMaintain / JybApply（否则 x86 会变成 _JybMaintain@4）。
//
// 【为什么要有守护线程】
// 亲和性是"每个窗口一份"的状态，窗口一旦销毁重建（浏览器切全屏、GPU 进程重启、
// 应用自己重建主窗口、远控软件改动显示拓扑后应用重建窗口……）就归零，而宿主进程
// 只能靠一次性注入去设置，抓不到"新窗口"这个时刻。让载荷自己留在目标进程里，
// 每 200ms 扫一遍本进程的顶层窗口、发现亲和性不一致就补上，是唯一低成本且
// 不依赖宿主存活的兜底方式（实测：同 HWND 上的隐藏/显示、切全屏、最小化还原、
// 改分辨率都不清零亲和性，只有重建窗口会清零——见 .probe/reset_probe_result.txt）。

#include <windows.h>
#include <stdbool.h>
#include "telemetry_protocol.h"

// CreateRemoteThread 只能直接传一个指针参数，所以参数必须打包成结构体，远端函数签名也必须是"单个指针"。
// 关键：hwnd 一律用 ULONGLONG（8 字节），保证 32/64 位下其余字段偏移一致——
// 用 ULONG_PTR 会让 32 位布局把后面的字段读串（踩过：affinity 读到句柄高 32 位 = 0，
// 结果变成 SetWindowDisplayAffinity(hwnd, WDA_NONE) 把保护关掉）。
typedef struct JYB_ARGS {
    ULONGLONG hwnd;
    DWORD     affinity;
    DWORD     owner_pid;   // 宿主进程 pid：宿主没了就自己收手，别把窗口永久锁死
} JYB_ARGS;

/* 守护节奏：
   - 平时 100ms 扫一遍已登记的目标（不是枚举所有窗口，只有 1~几个目标，开销极小）
   - 目标进程里自己装一个 WinEvent 钩子，窗口一 show/create 就立刻补一次（延迟 < 100ms）
   - 防绕过：把纯等待周期收紧到 100ms，外部或进程内代码把亲和性改回 WDA_NONE 后尽快补上，
     缩短“被关掉保护到重新生效”的窗口期。 */
#define JYB_SWEEP_MS       100
#define JYB_MIN_GAP_MS      50
#define JYB_MAX_TARGETS   128
/* SetWindowDisplayAffinity 返回成功但读回不一致时使用的内部失败码 */
#define JYB_ERR_VERIFY_FAIL 0xE0000005u

static volatile LONG g_want_affinity = 0;   // 0 = 守护停止
static volatile LONG g_guard_started = 0;
/* 多窗口保护名单：只守护明确传入的 HWND，绝不扩散到同进程其它窗口。
   g_state_lock 保护 g_targets / g_target_count 与 g_want_affinity 的成对变更。 */
static SRWLOCK g_state_lock = SRWLOCK_INIT;
static ULONGLONG g_targets[JYB_MAX_TARGETS];
static int g_target_count = 0;

/* ------------------------------------------------------------------ */
/* 诊断上报：只写宿主的命名管道，不落盘、不发网络                        */
/* 宿主不在 / 管道没建好 / 写失败 一律静默丢弃；这里绝不能阻塞守护线程   */
/* ------------------------------------------------------------------ */
static SRWLOCK       g_tel_lock = SRWLOCK_INIT;
static HANDLE        g_tel_pipe = INVALID_HANDLE_VALUE;
static DWORD         g_tel_owner = 0;
static volatile LONG g_tel_ok = 0;          /* 本轮补设成功次数 */
static volatile LONG g_tel_fail = 0;        /* 本轮补设失败次数 */
static volatile LONG g_tel_last_err = 0;
static DWORD         g_tel_last_report = 0;

static HANDLE jyb_tel_open(void) {
    wchar_t name[128];
    if (g_tel_owner == 0) return INVALID_HANDLE_VALUE;
    if (lstrlenW(JYB_TEL_PIPE_PREFIX) + 16 >= (int)(sizeof(name) / sizeof(name[0]))) {
        return INVALID_HANDLE_VALUE;
    }
    wsprintfW(name, L"%s%lu", JYB_TEL_PIPE_PREFIX, (unsigned long)g_tel_owner);
    /* 不等管道实例：宿主没起来就丢掉这条，下次事件再试 */
    return CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
}

static void jyb_tel(DWORD code, DWORD a, DWORD b, DWORD c) {
    jyb_tel_rec rec;
    DWORD written = 0;

    ZeroMemory(&rec, sizeof(rec));
    rec.size = (DWORD)sizeof(rec);
    rec.version = JYB_TEL_REC_VERSION;
    rec.tick = GetTickCount();
    rec.pid = GetCurrentProcessId();
    rec.code = code;
    rec.a = a;
    rec.b = b;
    rec.c = c;

    AcquireSRWLockExclusive(&g_tel_lock);
    if (g_tel_pipe == INVALID_HANDLE_VALUE) {
        g_tel_pipe = jyb_tel_open();
    }
    if (g_tel_pipe != INVALID_HANDLE_VALUE) {
        if (!WriteFile(g_tel_pipe, &rec, (DWORD)sizeof(rec), &written, NULL) ||
            written != (DWORD)sizeof(rec)) {
            /* 宿主退出后管道会立刻断开：关掉，下次事件再重建 */
            CloseHandle(g_tel_pipe);
            g_tel_pipe = INVALID_HANDLE_VALUE;
        }
    }
    ReleaseSRWLockExclusive(&g_tel_lock);
}

/* 只在有失败、且距上次上报超过 5 秒时才发汇总，避免每秒刷屏。
   被节流掉的那一轮计数直接丢弃——少报几条也比把日志打爆强。 */
static void jyb_tel_flush_sweep(void) {
    LONG ok = InterlockedExchange(&g_tel_ok, 0);
    LONG fail = InterlockedExchange(&g_tel_fail, 0);
    LONG last_err = InterlockedExchange(&g_tel_last_err, 0);
    DWORD now = GetTickCount();

    if (fail <= 0) return;
    if (g_tel_last_report != 0 && (DWORD)(now - g_tel_last_report) < 5000) return;
    g_tel_last_report = now;
    jyb_tel(JYB_TEL_SET_FAIL, (DWORD)last_err, (DWORD)fail, (DWORD)ok);
}

static bool jyb_verify_affinity(HWND hwnd, DWORD aff) {
    DWORD cur = 0;
    return GetWindowDisplayAffinity(hwnd, &cur) && cur == aff;
}

/* 调用设置并读回核对：SetWindowDisplayAffinity 返回 TRUE 也不代表一定生效，
   只有 GetWindowDisplayAffinity 读回期望值才算成功。 */
static bool jyb_try_set_affinity(HWND hwnd, DWORD aff, DWORD* out_err) {
    if (!SetWindowDisplayAffinity(hwnd, aff)) {
        if (out_err) *out_err = GetLastError();
        return false;
    }
    if (!jyb_verify_affinity(hwnd, aff)) {
        if (out_err) *out_err = JYB_ERR_VERIFY_FAIL;
        return false;
    }
    if (out_err) *out_err = 0;
    return true;
}

/* 错误 8（ERROR_NOT_ENOUGH_MEMORY）兜底：UpdateLayeredWindow 型逐像素分层窗口
   没有 DWM 重定向位图，SetWindowDisplayAffinity 会直接失败。短暂摘掉
   WS_EX_LAYERED 设置亲和性，再恢复原样式，并读回确认亲和性仍然保留。
   只有确实带 WS_EX_LAYERED 且返回错误 8 时才会走到这里。 */
static bool jyb_try_layered_affinity(HWND hwnd, DWORD aff, DWORD* out_err) {
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    BOOL ok;
    DWORD err = 0;

    if ((ex & WS_EX_LAYERED) == 0) return false;
    SetLastError(0);
    if (!SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED)) {
        if (out_err) *out_err = GetLastError();
        return false;
    }
    ok = jyb_try_set_affinity(hwnd, aff, &err);
    if (!ok) {
        /* 设置失败时也恢复原样式，避免目标窗口外观被一直改掉 */
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    }
    else {
        /* 恢复分层样式后再次读回：确认亲和性没有随样式恢复被清掉 */
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
        if (!jyb_verify_affinity(hwnd, aff)) {
            err = JYB_ERR_VERIFY_FAIL;
            ok = FALSE;
        }
        /* 恢复样式后如果读回失败，再尝试按原样补设一次（只有原样式下能成功才算数） */
        if (!ok) {
            DWORD retry_err = 0;
            if (jyb_try_set_affinity(hwnd, aff, &retry_err)) {
                err = 0;
                ok = TRUE;
            }
            else if (retry_err != 0) {
                err = retry_err;
            }
        }
    }
    if (out_err) *out_err = err;
    return ok != FALSE;
}

/* 设置一个窗口的亲和性：先直接设置；错误 8 走分层窗口兜底；仍不行按原逻辑
   短暂等待后重试一次（新建窗口可能还没有 DWM 表面）。 */
static bool jyb_set_affinity(HWND hwnd, DWORD aff, DWORD* out_err) {
    DWORD err = 0;

    if (jyb_try_set_affinity(hwnd, aff, &err)) return true;
    if (aff != 0 && err == ERROR_NOT_ENOUGH_MEMORY) {
        if (jyb_try_layered_affinity(hwnd, aff, &err)) return true;
    }
    Sleep(50);
    if (jyb_try_set_affinity(hwnd, aff, &err)) return true;
    if (aff != 0 && err == ERROR_NOT_ENOUGH_MEMORY) {
        if (jyb_try_layered_affinity(hwnd, aff, &err)) return true;
    }
    if (out_err) *out_err = err;
    return false;
}

/* 只把指定的那一个顶层窗口的亲和性对齐到 aff。
   设置保护时只处理可见窗口；撤销（aff == 0）时连隐藏窗口一起恢复。 */
static void jyb_apply_one(HWND hwnd, DWORD aff) {
    DWORD pid = 0;
    DWORD cur = 0;
    DWORD err = 0;
    if (hwnd == NULL || !IsWindow(hwnd)) {
        return;
    }
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) {
        return;
    }
    if (aff != 0 && !IsWindowVisible(hwnd)) {
        return;
    }
    if (GetWindowDisplayAffinity(hwnd, &cur) && cur == aff) {
        return;
    }
    if (jyb_set_affinity(hwnd, aff, &err)) {
        InterlockedIncrement(&g_tel_ok);
        return;
    }
    InterlockedIncrement(&g_tel_fail);
    InterlockedExchange(&g_tel_last_err, (LONG)err);
}

static bool jyb_target_present_locked(HWND hwnd) {
    int i;
    ULONGLONG v = (ULONGLONG)(ULONG_PTR)hwnd;
    for (i = 0; i < g_target_count; i++) {
        if (g_targets[i] == v) return true;
    }
    return false;
}

static bool jyb_target_add_locked(HWND hwnd) {
    ULONGLONG v = (ULONGLONG)(ULONG_PTR)hwnd;
    if (jyb_target_present_locked(hwnd)) return true;
    if (g_target_count >= JYB_MAX_TARGETS) return false;
    g_targets[g_target_count++] = v;
    return true;
}

static bool jyb_target_remove_locked(HWND hwnd) {
    ULONGLONG v = (ULONGLONG)(ULONG_PTR)hwnd;
    int i;
    for (i = 0; i < g_target_count; i++) {
        if (g_targets[i] == v) {
            g_targets[i] = g_targets[g_target_count - 1];
            g_target_count--;
            g_targets[g_target_count] = 0;
            return true;
        }
    }
    return false;
}

static void jyb_apply_all(DWORD aff) {
    int n;
    AcquireSRWLockShared(&g_state_lock);
    n = g_target_count;
    if (n > JYB_MAX_TARGETS) n = JYB_MAX_TARGETS;
    for (int i = 0; i < n; i++) {
        jyb_apply_one((HWND)(ULONG_PTR)g_targets[i], aff);
    }
    ReleaseSRWLockShared(&g_state_lock);
}

/* 只负责把守护线程从 MsgWait 里叫醒，真正的补设在循环里做 */
static void CALLBACK jyb_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                    LONG idObject, LONG idChild, DWORD thread, DWORD tick) {
    (void)hook; (void)event; (void)hwnd; (void)idChild; (void)thread; (void)tick;
    if (idObject != OBJID_WINDOW) {
        return;
    }
    PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
}

/* 诊断：JYB_INJECT_LOG=1 时把守护线程的关键步骤写到 %TEMP%\jyb_payload_log.txt（不依赖 CRT） */
static void jyb_dbg(const wchar_t* step, long v) {
    wchar_t path[MAX_PATH] = { 0 };
    wchar_t line[256];
    char flag[8] = { 0 };
    HANDLE file;
    DWORD written = 0;

    if (GetEnvironmentVariableA("JYB_INJECT_LOG", flag, 8) == 0) return;
    GetTempPathW(MAX_PATH, path);
    lstrcatW(path, L"jyb_payload_log.txt");
    wsprintfW(line, L"[%lu] %s = %ld\r\n", (unsigned long)GetCurrentProcessId(), step, v);
    file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    WriteFile(file, line, (DWORD)(lstrlenW(line) * sizeof(wchar_t)), &written, NULL);
    CloseHandle(file);
}

static DWORD jyb_start_guard(DWORD owner_pid);

static DWORD WINAPI jyb_guard_thread(LPVOID param) {
    DWORD owner_pid = (DWORD)(ULONG_PTR)param;
    HANDLE owner = NULL;
    HWINEVENTHOOK hook;
    DWORD last_sweep = 0;
    DWORD aff = 0;
    bool stop_all = false;
    MSG seed;

    if (owner_pid != 0) {
        owner = OpenProcess(SYNCHRONIZE, FALSE, owner_pid);
    }
    jyb_tel(JYB_TEL_START, (DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0), 0, 0);
    PeekMessageW(&seed, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, NULL, jyb_event_proc, 0, 0,
                           WINEVENT_OUTOFCONTEXT);
    jyb_dbg(L"hook", (long)(ULONG_PTR)hook);
    if (hook == NULL) {
        jyb_dbg(L"hook_err", (long)GetLastError());
        jyb_tel(JYB_TEL_HOOK_FAIL, (DWORD)GetLastError(), 0, 0);
    }
    else {
        jyb_tel(JYB_TEL_HOOK_OK, 0, 0, 0);
    }

    for (;;) {
        DWORD waited;
        MSG msg;
        int remaining = 0;
        bool pruned = false;

        AcquireSRWLockShared(&g_state_lock);
        aff = (DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0);
        remaining = g_target_count;
        ReleaseSRWLockShared(&g_state_lock);

        if (aff == 0) {
            if ((DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0) != 0) {
                continue;
            }
            break;
        }
        if (remaining == 0) {
            InterlockedExchange(&g_want_affinity, 0);
            break;
        }
        {
            int i;
            AcquireSRWLockExclusive(&g_state_lock);
            for (i = g_target_count - 1; i >= 0; i--) {
                HWND h = (HWND)(ULONG_PTR)g_targets[i];
                if (h == NULL || !IsWindow(h)) {
                    g_targets[i] = g_targets[g_target_count - 1];
                    g_target_count--;
                    g_targets[g_target_count] = 0;
                    pruned = true;
                }
            }
            if (g_target_count == 0) {
                InterlockedExchange(&g_want_affinity, 0);
            }
            ReleaseSRWLockExclusive(&g_state_lock);
            if (pruned) {
                jyb_tel(JYB_TEL_STOP, 0, 0, 0);
                continue;
            }
        }
        waited = MsgWaitForMultipleObjects(owner != NULL ? 1 : 0,
                                          owner != NULL ? &owner : NULL, FALSE,
                                          JYB_SWEEP_MS, QS_ALLINPUT);
        if (owner != NULL && waited == WAIT_OBJECT_0) {
            jyb_tel(JYB_TEL_OWNER_GONE, 0, 0, 0);
            stop_all = true;
            break;
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (owner == NULL && owner_pid != 0) {
            HANDLE probe = OpenProcess(SYNCHRONIZE, FALSE, owner_pid);
            if (probe != NULL) {
                CloseHandle(probe);
            }
            else if (GetLastError() == ERROR_INVALID_PARAMETER) {
                stop_all = true;
                break;
            }
        }
        {
            DWORD now = GetTickCount();
            if ((DWORD)(now - last_sweep) >= JYB_MIN_GAP_MS) {
                last_sweep = now;
                jyb_apply_all(aff);
                jyb_tel_flush_sweep();
            }
        }
    }
    if (hook != NULL) {
        UnhookWinEvent(hook);
    }
    {
        HWND stop_list[JYB_MAX_TARGETS];
        int stop_n = 0;
        bool restart = false;
        AcquireSRWLockExclusive(&g_state_lock);
        InterlockedExchange(&g_guard_started, 0);
        if (!stop_all && g_want_affinity != 0 && g_target_count > 0) {
            restart = true;
        }
        else {
            stop_n = g_target_count;
            if (stop_n > JYB_MAX_TARGETS) stop_n = JYB_MAX_TARGETS;
            for (int i = 0; i < stop_n; i++) stop_list[i] = (HWND)(ULONG_PTR)g_targets[i];
            g_target_count = 0;
            ZeroMemory(g_targets, sizeof(g_targets));
            InterlockedExchange(&g_want_affinity, 0);
        }
        ReleaseSRWLockExclusive(&g_state_lock);
        if (stop_n > 0) {
            for (int i = 0; i < stop_n; i++) {
                if (stop_list[i] != NULL && IsWindow(stop_list[i])) {
                    jyb_apply_one(stop_list[i], 0);
                }
            }
            jyb_tel_flush_sweep();
        }
        if (restart) {
            jyb_start_guard(owner_pid);
        }
    }
    if (owner != NULL) {
        CloseHandle(owner);
    }
    return 0;
}

static DWORD jyb_start_guard(DWORD owner_pid) {
    HANDLE thread;
    if (InterlockedCompareExchange(&g_guard_started, 1, 0) != 0) {
        return 1;   /* 已经在守护了 */
    }
    thread = CreateThread(NULL, 0, jyb_guard_thread, (LPVOID)(ULONG_PTR)owner_pid, 0, NULL);
    if (thread == NULL) {
        InterlockedExchange(&g_guard_started, 0);
        return 0;
    }
    CloseHandle(thread);
    return 1;
}

/* 对外的唯一入口：把 hwnd 加入/移出本进程的多窗口保护名单 */
__declspec(dllexport) DWORD WINAPI JybMaintain(JYB_ARGS* args) {
    DWORD err;
    HWND target;
    if (args == NULL) {
        return 0xE0000001u;
    }
    if (args->hwnd == 0) {
        return 0xE0000002u;
    }
    const DWORD requested = args->affinity;
    target = (HWND)(ULONG_PTR)args->hwnd;
    g_tel_owner = args->owner_pid;
    /* 解除和移出名单必须相对于持共享锁的刷新原子完成。
       否则刷新可能在清零后、移除前重新写回旧状态。 */
    if (requested == 0) AcquireSRWLockExclusive(&g_state_lock);
    if (!SetWindowDisplayAffinity(target, requested)) {
        err = GetLastError();
        if (requested == 0) ReleaseSRWLockExclusive(&g_state_lock);
        jyb_tel(JYB_TEL_MAINTAIN, requested, 0, err ? err : 0xE0000003u);
        return err ? err : 0xE0000003u;
    }
    if (requested == 0) {
        jyb_target_remove_locked(target);
        if (g_target_count == 0) {
            InterlockedExchange(&g_want_affinity, 0);
        }
        ReleaseSRWLockExclusive(&g_state_lock);
        jyb_tel(JYB_TEL_MAINTAIN, 0, 1, 0);
        jyb_tel(JYB_TEL_STOP, 0, 0, 0);
        return 1u;
    }
    jyb_tel(JYB_TEL_MAINTAIN, requested, 1, 0);
    {
        bool added;
        AcquireSRWLockExclusive(&g_state_lock);
        added = jyb_target_add_locked(target);
        if (added) {
            InterlockedExchange(&g_want_affinity, (LONG)requested);
        }
        ReleaseSRWLockExclusive(&g_state_lock);
        if (!added) {
            return 0xE0000004u;
        }
    }
    if (!jyb_start_guard(args->owner_pid)) {
        /* 守护起不来也不影响这一次已经写成功的亲和性 */
        return 1u;
    }
    jyb_apply_all(requested);
    jyb_tel_flush_sweep();
    return 1u;
}

/* 兼容旧导出名：老宿主调用 JybApply 时行为等价于 JybMaintain */
__declspec(dllexport) DWORD WINAPI JybApply(JYB_ARGS* args) {
    return JybMaintain(args);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst;
    (void)reason;
    (void)reserved;
    return TRUE;
}
