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
   - 平时 2s 扫一遍（约 0.2% 单核，抓屏类工具里可以忽略）
   - 目标进程里自己装一个 WinEvent 钩子，窗口一 show/create 就立刻补一次（延迟 < 100ms）
   之前是纯 200ms 轮询，实测目标进程要吃掉 1.7% 单核，对"高性能"这条要求不合格 */
#define JYB_SWEEP_MS     1000
#define JYB_MIN_GAP_MS    150

static volatile LONG g_want_affinity = 0;   // 0 = 守护停止
static volatile LONG g_guard_started = 0;
/* 单窗口保护状态：只守护这一个 HWND，绝不扩散到同进程其它窗口。
   g_state_lock 保护 g_target_hwnd 与 g_want_affinity 的成对切换。 */
static SRWLOCK g_state_lock = SRWLOCK_INIT;
static ULONGLONG g_target_hwnd = 0;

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

/* 只把指定的那一个顶层窗口的亲和性对齐到 aff。
   设置保护时只处理可见窗口；撤销（aff == 0）时连隐藏窗口一起恢复。 */
static void jyb_apply_one(HWND hwnd, DWORD aff) {
    DWORD pid = 0;
    DWORD cur = 0;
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
    /* 刚创建出来的窗口可能还没有 DWM 重定向表面，第一次 Set 会以
       ERROR_NOT_ENOUGH_MEMORY(8) 失败；短暂等一下再试一次就能成功。 */
    if (!SetWindowDisplayAffinity(hwnd, aff)) {
        DWORD err;
        Sleep(50);
        if (SetWindowDisplayAffinity(hwnd, aff)) {
            InterlockedIncrement(&g_tel_ok);
            return;
        }
        err = GetLastError();
        InterlockedIncrement(&g_tel_fail);
        InterlockedExchange(&g_tel_last_err, (LONG)err);
        return;
    }
    InterlockedIncrement(&g_tel_ok);
}

static void jyb_apply_target(DWORD aff) {
    HWND target;
    AcquireSRWLockShared(&g_state_lock);
    target = (HWND)(ULONG_PTR)g_target_hwnd;
    ReleaseSRWLockShared(&g_state_lock);
    if (target != NULL) {
        jyb_apply_one(target, aff);
    }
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
    /* 必须先建消息队列再装钩子：WINEVENT_OUTOFCONTEXT 依赖本线程的消息循环，
       队列不存在的瞬间装钩子会直接失败（踩过，表现为"补设要等 2s 兜底扫描"） */
    PeekMessageW(&seed, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    /* 注意：绝对不能加 WINEVENT_SKIPOWNPROCESS —— 钩子就装在目标进程里，
       要的正是在"本进程自己的窗口"创建/显示时被叫醒。 */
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
        HWND target;

        AcquireSRWLockShared(&g_state_lock);
        aff = (DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0);
        target = (HWND)(ULONG_PTR)g_target_hwnd;
        ReleaseSRWLockShared(&g_state_lock);

        if (aff == 0) {
            /* 撤销请求刚到达时不要直接退出：旧线程退出与新的 JybMaintain
               并发时会把刚设好的亲和性又清掉。 */
            if ((DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0) != 0) {
                continue;
            }
            break;
        }
        if (target == NULL || !IsWindow(target)) {
            bool cleared = false;
            AcquireSRWLockExclusive(&g_state_lock);
            if ((DWORD)InterlockedCompareExchange(&g_want_affinity, 0, 0) == aff &&
                (HWND)(ULONG_PTR)g_target_hwnd == target) {
                InterlockedExchange(&g_want_affinity, 0);
                g_target_hwnd = 0;
                cleared = true;
            }
            ReleaseSRWLockExclusive(&g_state_lock);
            if (cleared) {
                jyb_tel(JYB_TEL_STOP, 0, 0, 0);
                break;
            }
            continue;
        }
        waited = MsgWaitForMultipleObjects(owner != NULL ? 1 : 0,
                                          owner != NULL ? &owner : NULL, FALSE,
                                          JYB_SWEEP_MS, QS_ALLINPUT);
        if (owner != NULL && waited == WAIT_OBJECT_0) {
            jyb_tel(JYB_TEL_OWNER_GONE, 0, 0, 0);
            stop_all = true;
            break;   /* 宿主退出：收手，并还原唯一目标窗口 */
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        /* 拿不到 SYNCHRONIZE 句柄时（例如宿主完整性更高）用 pid 探测存活：
           进程不存在时 OpenProcess 返回 ERROR_INVALID_PARAMETER；
           权限不足时继续守护，等宿主退出、pid 消失后再收手。 */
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
                jyb_apply_target(aff);
                jyb_tel_flush_sweep();
            }
        }
    }
    if (hook != NULL) {
        UnhookWinEvent(hook);
    }
    /* 先释放“正在守护”标记，让退出期间到达的新 JybMaintain 能重新拉起线程。 */
    InterlockedExchange(&g_guard_started, 0);
    {
        ULONGLONG stop_target = 0;
        bool restart = false;
        AcquireSRWLockExclusive(&g_state_lock);
        {
            LONG cur_want = (LONG)InterlockedCompareExchange(&g_want_affinity, 0, 0);
            ULONGLONG cur_target = g_target_hwnd;
            if (stop_all || cur_want == 0) {
                stop_target = cur_target;
                g_target_hwnd = 0;
                InterlockedExchange(&g_want_affinity, 0);
            }
            else {
                /* 退出前又收到了新的保护请求：不要还原，直接交给新线程继续守护 */
                restart = true;
            }
        }
        ReleaseSRWLockExclusive(&g_state_lock);
        if (stop_target != 0) {
            HWND h = (HWND)(ULONG_PTR)stop_target;
            if (IsWindow(h)) {
                jyb_apply_one(h, 0);   /* 只还原唯一的目标窗口 */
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

/* 对外的唯一入口：设置 hwnd 的亲和性，并让本进程进入/退出单窗口守护状态 */
__declspec(dllexport) DWORD WINAPI JybMaintain(JYB_ARGS* args) {
    DWORD err;
    HWND target;
    if (args == NULL) {
        return 0xE0000001u;
    }
    if (args->hwnd == 0) {
        return 0xE0000002u;
    }
    target = (HWND)(ULONG_PTR)args->hwnd;
    g_tel_owner = args->owner_pid;
    if (!SetWindowDisplayAffinity(target, args->affinity)) {
        err = GetLastError();
        if (args->affinity != 0) {
            /* 切换到新目标失败：不要留下旧目标继续被守护，避免宿主状态与载荷脱节 */
            ULONGLONG old_target = 0;
            AcquireSRWLockExclusive(&g_state_lock);
            if (g_target_hwnd != 0 && (HWND)(ULONG_PTR)g_target_hwnd != target) {
                old_target = g_target_hwnd;
                g_target_hwnd = 0;
                InterlockedExchange(&g_want_affinity, 0);
            }
            ReleaseSRWLockExclusive(&g_state_lock);
            if (old_target != 0) {
                HWND oh = (HWND)(ULONG_PTR)old_target;
                if (IsWindow(oh)) {
                    if (!SetWindowDisplayAffinity(oh, WDA_NONE)) {
                        Sleep(50);
                        SetWindowDisplayAffinity(oh, WDA_NONE);
                    }
                }
            }
        }
        jyb_tel(JYB_TEL_MAINTAIN, args->affinity, 0, err ? err : 0xE0000003u);
        /* 失败时把 Win32 错误码带回去，0xE0000003 = 有错误码但为 0（不该发生） */
        return err ? err : 0xE0000003u;
    }
    jyb_tel(JYB_TEL_MAINTAIN, args->affinity, 1, 0);
    if (args->affinity == 0) {
        jyb_tel(JYB_TEL_STOP, 0, 0, 0);
        AcquireSRWLockExclusive(&g_state_lock);
        if ((HWND)(ULONG_PTR)g_target_hwnd == target) {
            InterlockedExchange(&g_want_affinity, 0);   /* 撤销：守护线程下一拍自己退出并还原 */
            g_target_hwnd = 0;
        }
        ReleaseSRWLockExclusive(&g_state_lock);
        return 1u;
    }
    {
        HWND old_target = NULL;
        AcquireSRWLockExclusive(&g_state_lock);
        old_target = (HWND)(ULONG_PTR)g_target_hwnd;
        g_target_hwnd = (ULONGLONG)(ULONG_PTR)target;
        InterlockedExchange(&g_want_affinity, (LONG)args->affinity);
        ReleaseSRWLockExclusive(&g_state_lock);
        /* 同进程切换目标：只把旧目标恢复为 WDA_NONE，绝不遗留两个受保护窗口。 */
        if (old_target != NULL && old_target != target && IsWindow(old_target)) {
            DWORD old_pid = 0;
            GetWindowThreadProcessId(old_target, &old_pid);
            if (old_pid == GetCurrentProcessId()) {
                if (!SetWindowDisplayAffinity(old_target, WDA_NONE)) {
                    Sleep(50);
                    SetWindowDisplayAffinity(old_target, WDA_NONE);
                }
            }
        }
    }
    if (!jyb_start_guard(args->owner_pid)) {
        /* 守护起不来也不影响这一次已经写成功的亲和性 */
        return 1u;
    }
    /* 立刻对齐一轮，别等 1s 之后 */
    jyb_apply_target(args->affinity);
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