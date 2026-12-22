// Regression tests for host-side multi-window guard state/reconciliation.
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable:4273)

#include "lilith_is_all_you_need.h"
BOOL WINAPI test_IsWindow(HWND);
HWND WINAPI test_GetAncestor(HWND, UINT);
DWORD WINAPI test_GetWindowThreadProcessId(HWND, LPDWORD);
DWORD WINAPI test_GetCurrentProcessId(void);
#define IsWindow test_IsWindow
#define GetAncestor test_GetAncestor
#define GetWindowThreadProcessId test_GetWindowThreadProcessId
#define GetCurrentProcessId test_GetCurrentProcessId
#include "guard.c"
#undef IsWindow
#undef GetAncestor
#undef GetWindowThreadProcessId
#undef GetCurrentProcessId

#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } } while (0)

struct fake_window {
    HWND hwnd;
    DWORD pid;
    bool exists;
};
static struct fake_window g_wins[8];
static int g_win_count = 0;
static DWORD g_host_pid = 9999;
static DWORD g_unsafe_pid = 0;

static struct fake_window* find_win(HWND hwnd) {
    for (int i = 0; i < g_win_count; i++) {
        if (g_wins[i].hwnd == hwnd) return &g_wins[i];
    }
    return NULL;
}
HWND add_fake_window(DWORD pid, int slot) {
    HWND h = (HWND)(ULONG_PTR)(0x1000 + slot);
    g_wins[g_win_count].hwnd = h;
    g_wins[g_win_count].pid = pid;
    g_wins[g_win_count].exists = true;
    g_win_count++;
    return h;
}

BOOL WINAPI test_IsWindow(HWND hwnd) {
    struct fake_window* w = find_win(hwnd);
    return w != NULL && w->exists;
}
HWND WINAPI test_GetAncestor(HWND hwnd, UINT flags) {
    (void)flags;
    return test_IsWindow(hwnd) ? hwnd : NULL;
}
DWORD WINAPI test_GetWindowThreadProcessId(HWND hwnd, LPDWORD out_pid) {
    struct fake_window* w = find_win(hwnd);
    if (w == NULL || !w->exists) {
        if (out_pid) *out_pid = 0;
        return 0;
    }
    if (out_pid) *out_pid = w->pid;
    return 1;
}
DWORD WINAPI test_GetCurrentProcessId(void) { return g_host_pid; }

// ---- recording doubles ---------------------------------------------------
struct inject_call {
    DWORD pid;
    HWND hwnd;
    DWORD affinity;
};
static struct inject_call g_inject[32];
static int g_inject_count = 0;
static bool g_inject_fail = false;
static DWORD g_inject_err = 0;

bool do_inject_anti_capture(DWORD pid, HWND hwnd, DWORD affinity,
                            struct inject_context* inject_ctx, DWORD* out_err) {
    (void)inject_ctx;
    if (g_inject_count < (int)(sizeof(g_inject) / sizeof(g_inject[0]))) {
        g_inject[g_inject_count].pid = pid;
        g_inject[g_inject_count].hwnd = hwnd;
        g_inject[g_inject_count].affinity = affinity;
        g_inject_count++;
    }
    if (g_inject_fail) {
        if (out_err) *out_err = g_inject_err;
        return false;
    }
    if (out_err) *out_err = 0;
    return true;
}
void remove_anti_capture(HWND hwnd, struct context* ctx) {
    (void)hwnd; (void)ctx;
}
bool is_unsafe_process_pid(DWORD pid) { return g_unsafe_pid != 0 && pid == g_unsafe_pid; }
bool decoy_is_own_window(struct context* ctx, HWND hwnd) { (void)ctx; (void)hwnd; return false; }
void config_save_guard_state(struct context* ctx) { (void)ctx; }
void safety_update_power(struct context* ctx) { (void)ctx; }
static int g_notify_count = 0;
void notify_refresh_status(struct context* ctx) { (void)ctx; g_notify_count++; }
void notify_refresh_status_async(struct context* ctx) { (void)ctx; g_notify_count++; }
static int g_balloon_count = 0;
static wchar_t g_balloon_text[256];
void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)flags;
    g_balloon_count++;
    if (text) StringCchCopyW(g_balloon_text, ARRAYSIZE(g_balloon_text), text);
    else g_balloon_text[0] = 0;
}
static int g_tel_count = 0;
void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    (void)level; (void)ev; (void)img; (void)msg; (void)a; (void)b; (void)c;
    g_tel_count++;
}
void tel_img_of(DWORD pid, char* out, int cap) { (void)pid; if (out && cap > 0) out[0] = 0; }

static bool has_inject(DWORD pid, HWND hwnd, DWORD affinity) {
    for (int i = 0; i < g_inject_count; i++) {
        if (g_inject[i].pid == pid && g_inject[i].hwnd == hwnd && g_inject[i].affinity == affinity)
            return true;
    }
    return false;
}
static void reset_calls(void) {
    g_inject_count = 0;
    g_inject_fail = false;
    g_inject_err = 0;
    g_notify_count = 0;
    g_balloon_count = 0;
    g_balloon_text[0] = 0;
    g_tel_count = 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    HWND wa = add_fake_window(100, 1);
    HWND wb = add_fake_window(100, 2);
    HWND wc = add_fake_window(200, 3);
    HWND wu = add_fake_window(300, 4);

    struct context ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    InitializeCriticalSection(&ctx.guard.lock);
    ctx.guard.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    ctx.guard.idle = CreateEventW(NULL, TRUE, TRUE, NULL);

    // Legacy bulk arm is disabled; explicit window arm is required.
    CHECK(guard_arm(&ctx, true) == false, "legacy guard_arm(on) refuses implicit range");
    guard_restore_saved(&ctx);
    CHECK(ctx.guard.armed == false, "guard_restore_saved does nothing");
    guard_sync_saved_entries(&ctx, false);
    CHECK(guard_arm_window(&ctx, NULL) == false, "null target rejected");
    CHECK(guard_disarm_window(&ctx, NULL) == false, "null disarm rejected");

    // Protect window A (pid 100).
    reset_calls();
    CHECK(guard_arm_window(&ctx, wa) == true, "arm window A succeeds");
    CHECK(guard_is_armed(&ctx) == true && guard_target_hwnd(&ctx) == wa &&
          guard_target_count(&ctx) == 1 && guard_is_target_armed(&ctx, wa),
          "target A recorded");
    guard_run_pending(&ctx);
    CHECK(has_inject(100, wa, WDA_EXCLUDEFROMCAPTURE), "injection targets only window A");
    CHECK(g_inject_count == 1, "single injection for A");
    struct guard_status_snapshot st;
    struct guard_status_snapshot tst;
    guard_get_status(&ctx, &st);
    guard_get_target_status(&ctx, wa, &tst);
    CHECK(st.active == 1 && st.ok == 1 && st.fail == 0, "status ok after A protected");
    CHECK(tst.active == 1 && tst.ok == 1 && tst.fail == 0, "per-target status ok for A");

    // Tick keeps the same target and does not inject another window.
    reset_calls();
    guard_tick(&ctx);
    guard_run_pending(&ctx);
    CHECK(g_inject_count == 0, "steady tick does not re-inject within recheck window");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 1 && st.ok == 1, "status remains ok");

    // Force reapply queues the target again.
    reset_calls();
    guard_force_reapply(&ctx);
    guard_run_pending(&ctx);
    CHECK(has_inject(100, wa, WDA_EXCLUDEFROMCAPTURE), "force reapply targets A");

    // Adding another window B in the same process keeps A protected.
    reset_calls();
    CHECK(guard_arm_window(&ctx, wb) == true, "add window B succeeds");
    CHECK(guard_target_hwnd(&ctx) == wa && guard_target_count(&ctx) == 2,
          "A and B both recorded");
    guard_get_target_status(&ctx, wb, &tst);
    CHECK(tst.active == 1 && tst.pending == 1 && tst.ok == 0, "B pending before worker runs");
    guard_run_pending(&ctx);
    CHECK(has_inject(100, wb, WDA_EXCLUDEFROMCAPTURE), "adding B injects B");
    CHECK(!has_inject(100, wa, WDA_NONE), "adding B does not release A");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 2 && st.ok == 2 && st.fail == 0, "status ok for A and B");

    // Adding a window from another process C keeps A and B protected too.
    reset_calls();
    CHECK(guard_arm_window(&ctx, wc) == true, "add window C (pid 200) succeeds");
    CHECK(guard_target_count(&ctx) == 3, "three targets recorded");
    guard_run_pending(&ctx);
    CHECK(has_inject(200, wc, WDA_EXCLUDEFROMCAPTURE), "adding C protects C");
    CHECK(!has_inject(100, wa, WDA_NONE) && !has_inject(100, wb, WDA_NONE),
          "adding C releases neither A nor B");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 3 && st.ok == 3, "status ok for A, B and C");

    // Failure status carries error code and retries on force (all active targets).
    reset_calls();
    g_inject_fail = true;
    g_inject_err = 8;
    guard_force_reapply(&ctx);
    guard_run_pending(&ctx);
    guard_get_status(&ctx, &st);
    CHECK(st.active == 3 && st.ok == 0 && st.fail == 3 && st.degraded_err == 8,
          "injection failure exposed in status for all targets");
    reset_calls();
    guard_force_reapply(&ctx);
    guard_run_pending(&ctx);
    guard_get_status(&ctx, &st);
    CHECK(st.active == 3 && st.ok == 3 && st.fail == 0, "successful retry restores ok status");

    // Closing one target removes only that target; other targets stay protected.
    reset_calls();
    find_win(wa)->exists = false;
    guard_tick(&ctx);
    CHECK(guard_is_armed(&ctx) && guard_target_count(&ctx) == 2 &&
          !guard_is_target_armed(&ctx, wa) && guard_is_target_armed(&ctx, wb),
          "closed target removed while B and C remain armed");
    CHECK(g_balloon_count == 1 && wcsstr(g_balloon_text, L"目标窗口已关闭") != NULL,
          "closed target notifies user");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 2 && st.ok == 2, "status keeps remaining targets after one closes");

    // Removing one target releases only that window and keeps others.
    reset_calls();
    CHECK(guard_disarm_window(&ctx, wb) == true, "remove window B");
    CHECK(guard_is_armed(&ctx) && guard_target_count(&ctx) == 1 &&
          !guard_is_target_armed(&ctx, wb) && guard_is_target_armed(&ctx, wc),
          "B removed while C remains armed");
    guard_run_pending(&ctx);
    CHECK(has_inject(100, wb, WDA_NONE), "removing B injects WDA_NONE for B");
    CHECK(!has_inject(200, wc, WDA_NONE), "removing B does not release C");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 1 && st.ok == 1, "status ok for remaining C");

    // Closing the last target stops protection and notifies.
    reset_calls();
    find_win(wc)->exists = false;
    guard_tick(&ctx);
    CHECK(guard_is_armed(&ctx) == false && guard_target_hwnd(&ctx) == NULL &&
          guard_target_count(&ctx) == 0,
          "last closed target stops protection");
    CHECK(g_balloon_count == 1 && wcsstr(g_balloon_text, L"目标窗口已关闭") != NULL,
          "last closed target notifies user");
    guard_get_status(&ctx, &st);
    CHECK(st.active == 0, "status cleared after all targets closed");

    // Unsafe process rejected.
    g_unsafe_pid = 300;
    CHECK(guard_arm_window(&ctx, wu) == false, "unsafe process window rejected");
    CHECK(guard_is_armed(&ctx) == false, "unsafe rejection leaves guard unarmed");
    g_unsafe_pid = 0;

    // Re-arm two windows and stop all at once.
    find_win(wa)->exists = true;
    find_win(wb)->exists = true;
    reset_calls();
    CHECK(guard_arm_window(&ctx, wa) == true, "re-arm window A");
    CHECK(guard_arm_window(&ctx, wb) == true, "re-arm window B");
    guard_run_pending(&ctx);
    reset_calls();
    CHECK(guard_disarm_all(&ctx) == true, "disarm all targets");
    CHECK(guard_is_armed(&ctx) == false && guard_target_count(&ctx) == 0,
          "disarm all clears targets");
    guard_run_pending(&ctx);
    CHECK(has_inject(100, wa, WDA_NONE) && has_inject(100, wb, WDA_NONE),
          "disarm all releases every target");

    // Shutdown with stopped worker synchronously releases all armed targets.
    reset_calls();
    CHECK(guard_arm_window(&ctx, wa) == true, "re-arm A before shutdown");
    CHECK(guard_arm_window(&ctx, wb) == true, "re-arm B before shutdown");
    reset_calls();
    guard_shutdown(&ctx);
    CHECK(has_inject(100, wa, WDA_NONE) && has_inject(100, wb, WDA_NONE),
          "shutdown synchronously releases all targets");
    CHECK(guard_is_armed(&ctx) == false && guard_target_hwnd(&ctx) == NULL,
          "shutdown clears guard state");

    if (ctx.guard.wake) CloseHandle(ctx.guard.wake);
    if (ctx.guard.idle) CloseHandle(ctx.guard.idle);
    DeleteCriticalSection(&ctx.guard.lock);
    printf("test_guard: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
