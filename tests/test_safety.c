// Regression tests for safety.c with simulated registry/mutex/watchdog.
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable:4273) // test doubles replace dllimport declarations

#define CreateMutexW test_CreateMutexW
#define PostMessageW test_PostMessageW
#define RegOpenKeyExW test_RegOpenKeyExW
#define RegQueryValueExW test_RegQueryValueExW
#define RegSetValueExW test_RegSetValueExW
#define RegDeleteValueW test_RegDeleteValueW
#define RegCloseKey test_RegCloseKey
#define GetModuleFileNameW test_GetModuleFileNameW
#define GetTickCount test_GetTickCount
#define WaitForSingleObject test_WaitForSingleObject
#define MessageBoxW test_MessageBoxW
#include "lilith_is_all_you_need.h"
#include "safety.c"
#undef CreateMutexW
#undef PostMessageW
#undef RegOpenKeyExW
#undef RegQueryValueExW
#undef RegSetValueExW
#undef RegDeleteValueW
#undef RegCloseKey
#undef GetModuleFileNameW
#undef GetTickCount
#undef WaitForSingleObject
#undef MessageBoxW

#include "guard.h"
#include "notify.h"
#include "telemetry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

// ---- test state ----------------------------------------------------------
static bool g_mutex_exists = false;
static int g_mutex_creates = 0;
static int g_broadcast_count = 0;
static UINT g_broadcast_msg = 0;

static bool g_reg_open_fail = false;
static bool g_run_exists = false;
static wchar_t g_run_value[1024];
static int g_reg_set_calls = 0;
static int g_reg_delete_calls = 0;

static const wchar_t* g_fake_exe = L"C:\\FakeDir\\JiYuBlind.exe";
static volatile LONG g_fake_tick = 0;
static int g_msgbox_count = 0;
static wchar_t g_msgbox_text[512];
static int g_msgbox_result = IDNO;

static int g_balloon_count = 0;
static wchar_t g_balloon_text[320];
static int g_tel_events = 0;
static int g_guard_force_calls = 0;
static int g_guard_kick_calls = 0;

struct guard_status_snapshot g_status;

// ---- test doubles --------------------------------------------------------
HANDLE WINAPI test_CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL initial, LPCWSTR name) {
    (void)sa; (void)initial;
    g_mutex_creates++;
    if (name != NULL && wcsstr(name, L"JiYuBlind") == NULL) return NULL;
    HANDLE h = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_mutex_exists) SetLastError(ERROR_ALREADY_EXISTS);
    else SetLastError(0);
    return h;
}

BOOL WINAPI test_PostMessageW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp; (void)lp;
    if (hwnd == HWND_BROADCAST) {
        g_broadcast_count++;
        g_broadcast_msg = msg;
        return TRUE;
    }
    return TRUE;
}

LONG WINAPI test_RegOpenKeyExW(HKEY hkey, LPCWSTR sub, DWORD opt, REGSAM sam, PHKEY out) {
    (void)hkey; (void)sub; (void)opt; (void)sam;
    if (g_reg_open_fail) return ERROR_ACCESS_DENIED;
    if (out) *out = (HKEY)(ULONG_PTR)0x1234;
    return ERROR_SUCCESS;
}
LONG WINAPI test_RegQueryValueExW(HKEY hkey, LPCWSTR name, LPDWORD res, LPDWORD type,
                                  LPBYTE data, LPDWORD size) {
    (void)hkey; (void)res;
    if (name == NULL || wcscmp(name, L"JiYuBlind") != 0) return ERROR_FILE_NOT_FOUND;
    if (!g_run_exists) return ERROR_FILE_NOT_FOUND;
    if (type) *type = REG_SZ;
    if (data && size) {
        DWORD bytes = (DWORD)((wcslen(g_run_value) + 1) * sizeof(wchar_t));
        if (*size < bytes) { *size = bytes; return ERROR_MORE_DATA; }
        memcpy(data, g_run_value, bytes);
        *size = bytes;
    }
    return ERROR_SUCCESS;
}
LONG WINAPI test_RegSetValueExW(HKEY hkey, LPCWSTR name, DWORD res, DWORD type,
                                const BYTE* data, DWORD size) {
    (void)hkey; (void)res; (void)type;
    if (name == NULL || wcscmp(name, L"JiYuBlind") != 0) return ERROR_FILE_NOT_FOUND;
    g_reg_set_calls++;
    if (data && size >= sizeof(wchar_t)) {
        DWORD chars = size / sizeof(wchar_t);
        if (chars >= ARRAYSIZE(g_run_value)) chars = ARRAYSIZE(g_run_value) - 1;
        memcpy(g_run_value, data, chars * sizeof(wchar_t));
        g_run_value[chars] = 0;
        g_run_exists = true;
    }
    return ERROR_SUCCESS;
}
LONG WINAPI test_RegDeleteValueW(HKEY hkey, LPCWSTR name) {
    (void)hkey;
    if (name == NULL || wcscmp(name, L"JiYuBlind") != 0) return ERROR_FILE_NOT_FOUND;
    if (!g_run_exists) return ERROR_FILE_NOT_FOUND;
    g_reg_delete_calls++;
    g_run_exists = false;
    g_run_value[0] = 0;
    return ERROR_SUCCESS;
}
LONG WINAPI test_RegCloseKey(HKEY hkey) { (void)hkey; return ERROR_SUCCESS; }

DWORD WINAPI test_GetModuleFileNameW(HMODULE mod, LPWSTR buf, DWORD size) {
    (void)mod;
    StringCchCopyW(buf, size, g_fake_exe);
    return (DWORD)wcslen(buf);
}

DWORD WINAPI test_GetTickCount(void) {
    return (DWORD)InterlockedCompareExchange(&g_fake_tick, 0, 0);
}
DWORD WINAPI test_WaitForSingleObject(HANDLE h, DWORD ms) {
    (void)h; (void)ms;
    InterlockedExchangeAdd(&g_fake_tick, 60000);
    return WAIT_TIMEOUT;
}

int WINAPI test_MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) {
    (void)owner; (void)caption; (void)type;
    g_msgbox_count++;
    if (text) StringCchCopyW(g_msgbox_text, ARRAYSIZE(g_msgbox_text), text);
    else g_msgbox_text[0] = 0;
    return g_msgbox_result;
}

// Stubs for other production modules referenced by safety.c
void guard_force_reapply(struct context* ctx) { (void)ctx; g_guard_force_calls++; }
void guard_kick(struct context* ctx) { (void)ctx; g_guard_kick_calls++; }
void guard_get_status(struct context* ctx, struct guard_status_snapshot* out) {
    (void)ctx;
    if (out) *out = g_status;
}
void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)title; (void)flags;
    g_balloon_count++;
    if (text) StringCchCopyW(g_balloon_text, ARRAYSIZE(g_balloon_text), text);
    else g_balloon_text[0] = 0;
    if (ctx != NULL) {
        InterlockedExchange(&ctx->safety.stop, 1); // stop the watchdog after one balloon
    }
}
void notify_refresh_status_async(struct context* ctx) { (void)ctx; }
void tel_wake_writer(void) {}
void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    (void)level; (void)ev; (void)img; (void)msg; (void)a; (void)b; (void)c;
    g_tel_events++;
}

static void reset_state(void) {
    g_mutex_exists = false;
    g_mutex_creates = 0;
    g_broadcast_count = 0;
    g_broadcast_msg = 0;
    g_reg_open_fail = false;
    g_run_exists = false;
    g_run_value[0] = 0;
    g_reg_set_calls = 0;
    g_reg_delete_calls = 0;
    g_msgbox_count = 0;
    g_msgbox_text[0] = 0;
    g_msgbox_result = IDNO;
    g_balloon_count = 0;
    g_balloon_text[0] = 0;
    g_tel_events = 0;
    g_guard_force_calls = 0;
    g_guard_kick_calls = 0;
    ZeroMemory(&g_status, sizeof(g_status));
    InterlockedExchange(&g_fake_tick, 0);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    struct context ctx; ZeroMemory(&ctx, sizeof(ctx));

    // ---- single instance ----
    reset_state();
    CHECK(safety_acquire_single_instance(&ctx) == true, "first instance acquires mutex");
    CHECK(ctx.safety.single_mutex != NULL, "single mutex handle stored");
    CHECK(g_broadcast_count == 0, "first instance does not broadcast");
    g_mutex_exists = true;
    CHECK(safety_acquire_single_instance(&ctx) == false, "second instance rejected");
    CHECK(g_broadcast_count == 1, "second instance broadcasts show-panel message");
    CHECK(g_broadcast_msg == safety_show_panel_message(), "broadcast uses registered message");
    if (ctx.safety.single_mutex) CloseHandle(ctx.safety.single_mutex);

    // ---- autostart registry simulation ----
    reset_state();
    ZeroMemory(&ctx, sizeof(ctx));
    CHECK(safety_autostart_apply(&ctx, true) == true, "enable autostart succeeds");
    CHECK(g_run_exists && wcscmp(g_run_value, L"\"C:\\FakeDir\\JiYuBlind.exe\"") == 0,
          "autostart value quoted exe path");
    CHECK(g_reg_set_calls == 1, "first enable writes registry once");
    CHECK(safety_autostart_apply(&ctx, true) == true, "repeat enable succeeds");
    CHECK(g_reg_set_calls == 1, "matching autostart does not rewrite registry");
    CHECK(safety_autostart_apply(&ctx, false) == true, "disable autostart succeeds");
    CHECK(!g_run_exists && g_reg_delete_calls == 1, "disable removes registry value");
    CHECK(safety_autostart_apply(&ctx, false) == true, "repeat disable succeeds");
    CHECK(g_reg_delete_calls == 1, "missing value is already disabled");
    g_reg_open_fail = true;
    CHECK(safety_autostart_apply(&ctx, true) == false, "registry open failure reported");
    CHECK(g_tel_events >= 1, "registry failure logged");
    g_reg_open_fail = false;

    // ---- exit confirmation ----
    reset_state();
    CHECK(safety_confirm_exit(&ctx, NULL) == true, "unarmed exit has no confirmation");
    CHECK(g_msgbox_count == 0, "unarmed exit no modal");
    ctx.guard.armed = true;
    g_status.active = 1; g_status.ok = 1; g_status.fail = 0;
    g_msgbox_result = IDNO;
    CHECK(safety_confirm_exit(&ctx, NULL) == false, "IDNO cancels exit");
    CHECK(g_msgbox_count == 1 && wcsstr(g_msgbox_text, L"退出后会撤销保护") != NULL,
          "exit confirmation text shown");
    g_msgbox_result = IDYES;
    CHECK(safety_confirm_exit(&ctx, NULL) == true, "IDYES confirms exit");

    // ---- watchdog text must not direct users to the disabled Apply button ----
    reset_state();
    ZeroMemory(&ctx, sizeof(ctx));
    InitializeCriticalSection(&ctx.guard.lock);
    safety_watchdog_proc(&ctx);
    DeleteCriticalSection(&ctx.guard.lock);
    CHECK(g_balloon_count == 1, "watchdog emits one unarmed reminder");
    CHECK(wcsstr(g_balloon_text, L"还未开启防录屏保护") != NULL,
          "watchdog prompts user to enable protection");
    CHECK(wcsstr(g_balloon_text, L"选择一个窗口") != NULL && wcsstr(g_balloon_text, L"应用") != NULL,
          "watchdog instructs selecting one window and applying");

    printf("test_safety: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
