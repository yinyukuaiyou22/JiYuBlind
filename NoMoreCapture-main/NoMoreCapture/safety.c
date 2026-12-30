// safety.c —— 单实例、开机自启、防睡眠/唤醒、看门狗、退出确认
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "safety.h"
#include "guard.h"
#include "notify.h"
#include "telemetry.h"
#include <strsafe.h>

#pragma comment(lib, "advapi32.lib")

static DWORD WINAPI safety_watchdog_proc(LPVOID param) {
    struct context* ctx = (struct context*)param;
    DWORD last_stall_log = 0;
    if (ctx == NULL) return 0;
    for (;;) {
        if (WaitForSingleObject(ctx->safety.watchdog_stop, 5000) == WAIT_OBJECT_0) break;
        if (InterlockedCompareExchange(&ctx->safety.stop, 0, 0) != 0) break;
        EnterCriticalSection(&ctx->guard.lock);
        bool armed = ctx->guard.armed;
        DWORD last_tick = (DWORD)InterlockedCompareExchange(&ctx->guard.last_tick, 0, 0);
        LeaveCriticalSection(&ctx->guard.lock);
        DWORD now = GetTickCount();
        if (!armed) {
            /* U1 与通知规则：正常启动未开启时不弹催促气泡，未开启/已停止状态由面板
               （“选择窗口后点击应用”“已停止”）和托盘表达；用户主动停止后也不再催促。
               看门狗仅保留卡顿检测节拍。 */
            continue;
        }
        if (last_tick == 0) continue;
        DWORD gap = now - last_tick;
        if (gap >= 15000 && (last_stall_log == 0 || (DWORD)(now - last_stall_log) >= 60000)) {
            last_stall_log = now;
            tel_event(TEL_LVL_WARN, "guard.stall", "", "ui tick stalled",
                      (long)gap, 0, 0);
        }
    }
    return 0;
}

UINT safety_show_panel_message(void) {
    static UINT msg = 0;
    if (msg == 0) {
        msg = RegisterWindowMessageW(L"JiYuBlind.ShowPanel");
    }
    return msg;
}

bool safety_acquire_single_instance(struct context* ctx, bool background_mode) {
    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\JiYuBlind.Host");
    if (mutex == NULL) return true;   /* 无法创建互斥量时不阻塞主功能 */
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        /* 后台/非交互启动（如开机自启再次触发）只通知已有实例，不唤出面板、不抢前台 */
        PostMessageW(HWND_BROADCAST, safety_show_panel_message(), 0,
                     background_mode ? SAFETY_SHOW_PANEL_SILENT : 0);
        return false;
    }
    if (ctx != NULL) ctx->safety.single_mutex = mutex;
    return true;
}

static bool registry_autostart_matches(const wchar_t* expected, bool* out_exists) {
    HKEY key = NULL;
    wchar_t value[1024] = { 0 };
    DWORD type = 0;
    DWORD size = sizeof(value);
    bool should_exist = expected != NULL && expected[0] != L'\0';
    if (out_exists) *out_exists = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return !should_exist;
    }
    LONG rc = RegQueryValueExW(key, L"JiYuBlind", NULL, &type, (LPBYTE)value, &size);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || type != REG_SZ) return !should_exist;
    if (out_exists) *out_exists = true;
    if (!should_exist) return false;
    return wcscmp(value, expected) == 0;
}

bool safety_autostart_apply(struct context* ctx, bool enable) {
    wchar_t exe[MAX_PATH] = { 0 };
    wchar_t quoted[MAX_PATH + 32] = { 0 };
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    /* 开机自启属于后台启动：带 --background 只驻留托盘，不显示任何窗口、不抢前台 */
    StringCchPrintfW(quoted, sizeof(quoted) / sizeof(quoted[0]), L"\"%s\" --background", exe);
    bool exists = false;
    bool matches = registry_autostart_matches(enable ? quoted : L"", &exists);
    if (matches) return true;
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        if (ctx) tel_event(TEL_LVL_WARN, "autostart.fail", "", "open registry failed", 0, 0, 0);
        return false;
    }
    LONG rc;
    if (enable) {
        DWORD bytes = (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(key, L"JiYuBlind", 0, REG_SZ, (const BYTE*)quoted, bytes);
    }
    else {
        rc = RegDeleteValueW(key, L"JiYuBlind");
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (ctx) {
        tel_event(rc == ERROR_SUCCESS ? TEL_LVL_INFO : TEL_LVL_WARN,
                  rc == ERROR_SUCCESS ? "autostart.set" : "autostart.fail",
                  "", enable ? "enabled" : "disabled",
                  enable ? 1 : 0, (long)rc, 0);
    }
    return rc == ERROR_SUCCESS;
}

void safety_update_power(struct context* ctx) {
    if (ctx == NULL) return;
    bool want_block = ctx->guard.armed && ctx->prevent_sleep != 0;
    if (want_block) {
        if (!ctx->safety.sleep_blocked) {
            if (SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) != 0) {
                ctx->safety.sleep_blocked = 1;
                tel_event(TEL_LVL_INFO, "power.hold", "", "sleep prevented while armed", 0, 0, 0);
            }
        }
        else {
            /* 其他程序可能改过线程执行状态，定期重申一次（开销极小） */
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
        }
    }
    else if (ctx->safety.sleep_blocked) {
        SetThreadExecutionState(ES_CONTINUOUS);
        ctx->safety.sleep_blocked = 0;
        tel_event(TEL_LVL_INFO, "power.hold", "", "sleep allowed", 0, 0, 0);
    }
}

void safety_on_power(struct context* ctx, WPARAM wparam) {
    if (ctx == NULL) return;
    if (wparam == PBT_APMSUSPEND) {
        tel_event(TEL_LVL_INFO, "power.suspend", "", "system suspend",
                  (long)ctx->guard.armed, 0, 0);
        tel_wake_writer();
    }
    else if (wparam == PBT_APMRESUMEAUTOMATIC ||
             wparam == PBT_APMRESUMESUSPEND ||
             wparam == PBT_APMRESUMECRITICAL) {
        tel_event(TEL_LVL_INFO, "power.resume", "", "system resume",
                  (long)wparam, 0, 0);
        if (ctx->guard.armed) {
            /* U5：恢复后只发起重新校验，不提前弹“已恢复/已应用”；处理中状态由面板/托盘表达，
               真正失败时由 guard 降级提醒（同一异常仅一次）。 */
            guard_force_reapply(ctx);
        }
        safety_update_power(ctx);
        notify_refresh_status_async(ctx);
    }
}

void safety_on_session(struct context* ctx, WPARAM wparam) {
    if (ctx == NULL) return;
    const char* msg = "session change";
    bool reapply = false;
    switch (wparam) {
    case WTS_CONSOLE_CONNECT: msg = "console connect"; reapply = true; break;
    case WTS_CONSOLE_DISCONNECT: msg = "console disconnect"; break;
    case WTS_REMOTE_CONNECT: msg = "remote connect"; reapply = true; break;
    case WTS_REMOTE_DISCONNECT: msg = "remote disconnect"; break;
    case WTS_SESSION_LOGON: msg = "session logon"; reapply = true; break;
    case WTS_SESSION_LOGOFF: msg = "session logoff"; break;
    case WTS_SESSION_LOCK: msg = "session lock"; break;
    case WTS_SESSION_UNLOCK: msg = "session unlock"; reapply = true; break;
    case WTS_SESSION_REMOTE_CONTROL: msg = "session remote control"; reapply = true; break;
    default: break;
    }
    tel_event(TEL_LVL_INFO, "session.change", "", msg, (long)wparam, reapply ? 1 : 0, 0);
    if (ctx->guard.armed) {
        if (reapply) {
            /* U5：会话切换/解锁后仅重新下发，未收到成功结果前不得提示“已应用”；
               正常恢复不弹气泡，状态变化走 notify_refresh。 */
            guard_force_reapply(ctx);
        }
        else {
            guard_kick(ctx);
        }
    }
    safety_update_power(ctx);
    notify_refresh_status_async(ctx);
}

void safety_on_display_change(struct context* ctx) {
    static DWORD last_log = 0;
    if (ctx == NULL) return;
    DWORD now = GetTickCount();
    if (last_log == 0 || (DWORD)(now - last_log) >= 5000) {
        last_log = now;
        tel_event(TEL_LVL_INFO, "display.change", "", "display/setting changed",
                  (long)ctx->guard.armed, 0, 0);
    }
    if (ctx->guard.armed) {
        guard_force_reapply(ctx);
    }
}

bool safety_confirm_exit(struct context* ctx, HWND owner) {
    if (ctx == NULL) return true;
    if (!ctx->guard.armed) return true;
    struct guard_status_snapshot st;
    ZeroMemory(&st, sizeof(st));
    guard_get_status(ctx, &st);
    wchar_t text[512];
    wchar_t summary[256];
    summary[0] = L'\0';
    /* U5：退出确认必须区分“已收到成功结果（已应用）”与“仍在处理中/失败”，
       只有处理中项时不得使用“正在保护”这类已成功口吻。 */
    if (st.fail > 0) {
        if (st.ok > 0 && st.pending > 0) {
            StringCchPrintfW(summary, ARRAYSIZE(summary),
                L"已应用 %d 个，处理中 %d 个，失败 %d 个", st.ok, st.pending, st.fail);
        }
        else if (st.ok > 0) {
            StringCchPrintfW(summary, ARRAYSIZE(summary),
                L"已应用 %d 个，失败 %d 个", st.ok, st.fail);
        }
        else if (st.pending > 0) {
            StringCchPrintfW(summary, ARRAYSIZE(summary),
                L"处理中 %d 个，失败 %d 个（均未确认成功）", st.pending, st.fail);
        }
        else {
            StringCchPrintfW(summary, ARRAYSIZE(summary), L"%d 个窗口应用失败", st.fail);
        }
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
            L"当前保护状态：%ls（错误码 %lu）。\n"
            L"可先在控制面板查看原因并重试；退出后会撤销保护，确定退出吗？",
            summary, (unsigned long)st.degraded_err);
    }
    else if (st.pending > 0 && st.ok == 0) {
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
            L"当前有 %d 个窗口正在应用保护，尚未收到成功确认。\n"
            L"退出后会撤销保护，确定退出吗？", st.pending);
    }
    else if (st.ok > 0 && st.pending > 0) {
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
            L"当前已应用 %d 个窗口，另有 %d 个正在处理中（尚未确认成功）。\n"
            L"退出后会撤销保护，确定退出吗？", st.ok, st.pending);
    }
    else if (st.ok > 1) {
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
            L"当前已应用并保护 %d 个窗口。\n退出后会撤销保护，确定退出吗？", st.ok);
    }
    else if (st.ok == 1) {
        StringCchCopyW(text, sizeof(text) / sizeof(text[0]),
            L"当前已应用并保护所选窗口。\n退出后会撤销保护，确定退出吗？");
    }
    else if (st.active > 0) {
        StringCchCopyW(text, sizeof(text) / sizeof(text[0]),
            L"当前窗口正在处理中，尚未确认保护成功。\n退出后会撤销保护，确定退出吗？");
    }
    else {
        StringCchCopyW(text, sizeof(text) / sizeof(text[0]),
            L"当前正在保护所选窗口。\n退出后会撤销保护，确定退出吗？");
    }
    return MessageBoxW(owner, text, L"JiYuBlind - 确认退出",
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SYSTEMMODAL) == IDYES;
}

void safety_init(struct context* ctx) {
    if (ctx == NULL) return;
    InterlockedExchange(&ctx->safety.stop, 0);
    ctx->safety.sleep_blocked = 0;
    safety_autostart_apply(ctx, ctx->autostart != 0);
    if (ctx->safety.watchdog_stop == NULL) {
        ctx->safety.watchdog_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    }
    if (ctx->safety.watchdog_thread == NULL && ctx->safety.watchdog_stop != NULL) {
        ctx->safety.watchdog_thread = CreateThread(NULL, 0, safety_watchdog_proc, ctx, 0, NULL);
    }
}

void safety_shutdown(struct context* ctx) {
    if (ctx == NULL) return;
    InterlockedExchange(&ctx->safety.stop, 1);
    if (ctx->safety.watchdog_stop != NULL) SetEvent(ctx->safety.watchdog_stop);
    if (ctx->safety.watchdog_thread != NULL) {
        WaitForSingleObject(ctx->safety.watchdog_thread, 2000);
        CloseHandle(ctx->safety.watchdog_thread);
        ctx->safety.watchdog_thread = NULL;
    }
    if (ctx->safety.watchdog_stop != NULL) {
        CloseHandle(ctx->safety.watchdog_stop);
        ctx->safety.watchdog_stop = NULL;
    }
    if (ctx->safety.sleep_blocked) {
        SetThreadExecutionState(ES_CONTINUOUS);
        ctx->safety.sleep_blocked = 0;
    }
    if (ctx->safety.single_mutex != NULL) {
        ReleaseMutex(ctx->safety.single_mutex);
        CloseHandle(ctx->safety.single_mutex);
        ctx->safety.single_mutex = NULL;
    }
}
