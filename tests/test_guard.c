// Regression tests for host-side multi-window guard state/reconciliation.
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable:4273)

#include "lilith_is_all_you_need.h"
BOOL WINAPI test_IsWindow(HWND);
HWND WINAPI test_GetAncestor(HWND, UINT);
DWORD WINAPI test_GetWindowThreadProcessId(HWND, LPDWORD);
DWORD WINAPI test_GetCurrentProcessId(void);
HANDLE WINAPI test_OpenProcess(DWORD access, BOOL inherit, DWORD pid);
BOOL WINAPI test_QueryFullProcessImageNameW(HANDLE proc, DWORD flags, LPWSTR name, PDWORD size);
BOOL WINAPI test_CloseHandle(HANDLE h);
#define IsWindow test_IsWindow
#define GetAncestor test_GetAncestor
#define GetWindowThreadProcessId test_GetWindowThreadProcessId
#define GetCurrentProcessId test_GetCurrentProcessId
#define OpenProcess test_OpenProcess
#define QueryFullProcessImageNameW test_QueryFullProcessImageNameW
#define CloseHandle test_CloseHandle
#include "guard.c"
#undef IsWindow
#undef GetAncestor
#undef GetWindowThreadProcessId
#undef GetCurrentProcessId
#undef OpenProcess
#undef QueryFullProcessImageNameW
#undef CloseHandle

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
    bool valid;
    bool zoomed;
    bool monitor_ok;
    RECT rect;
    RECT monitor_rect;
    wchar_t exe[MAX_PATH];
    wchar_t title[256];
    UINT dpi;
};
static struct fake_window g_wins[32];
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
    struct fake_window* w = &g_wins[g_win_count++];
    ZeroMemory(w, sizeof(*w));
    w->hwnd = h;
    w->pid = pid;
    w->exists = true;
    w->valid = true;
    w->zoomed = false;
    w->monitor_ok = true;
    w->rect.left = 100; w->rect.top = 100; w->rect.right = 900; w->rect.bottom = 700;
    w->monitor_rect.left = 0; w->monitor_rect.top = 0;
    w->monitor_rect.right = 1920; w->monitor_rect.bottom = 1080;
    StringCchPrintfW(w->exe, ARRAYSIZE(w->exe), L"app%lu.exe", (unsigned long)pid);
    StringCchPrintfW(w->title, ARRAYSIZE(w->title), L"Win %d", slot);
    w->dpi = 96;
    return h;
}
static void set_fake_scope(HWND hwnd, const wchar_t* exe, const wchar_t* title, int mode) {
    struct fake_window* w = find_win(hwnd);
    if (w == NULL) return;
    if (exe != NULL) StringCchCopyW(w->exe, ARRAYSIZE(w->exe), exe);
    if (title != NULL) StringCchCopyW(w->title, ARRAYSIZE(w->title), title);
    w->zoomed = (mode == GUARD_DISPLAY_MAXIMIZED);
    if (mode == GUARD_DISPLAY_FULLSCREEN) {
        w->rect = w->monitor_rect;
    }
    else if (mode == GUARD_DISPLAY_MAXIMIZED) {
        w->rect = w->monitor_rect;
        w->rect.bottom -= 40;
    }
    else if (mode == GUARD_DISPLAY_NORMAL) {
        w->rect.left = w->monitor_rect.left + 100;
        w->rect.top = w->monitor_rect.top + 100;
        w->rect.right = w->rect.left + 800;
        w->rect.bottom = w->rect.top + 600;
    }
}
static void set_fake_monitor(HWND hwnd, LONG l, LONG t, LONG r, LONG b, UINT dpi) {
    struct fake_window* w = find_win(hwnd);
    if (w == NULL) return;
    w->monitor_rect.left = l; w->monitor_rect.top = t;
    w->monitor_rect.right = r; w->monitor_rect.bottom = b;
    w->dpi = dpi;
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

HANDLE WINAPI test_OpenProcess(DWORD access, BOOL inherit, DWORD pid) {
    (void)access; (void)inherit;
    return (HANDLE)(ULONG_PTR)(0x71000000u | (pid & 0xFFFFu));
}
BOOL WINAPI test_QueryFullProcessImageNameW(HANDLE proc, DWORD flags, LPWSTR name, PDWORD size) {
    (void)flags;
    DWORD pid = (DWORD)((uintptr_t)proc & 0xFFFFu);
    wchar_t exe[MAX_PATH] = { 0 };
    for (int i = 0; i < g_win_count; i++) {
        if (g_wins[i].pid == pid && g_wins[i].exe[0] != L'\0') {
            StringCchCopyW(exe, ARRAYSIZE(exe), g_wins[i].exe);
            break;
        }
    }
    if (exe[0] == L'\0') return FALSE;
    StringCchPrintfW(name, *size, L"C:\\fake\\%ls", exe);
    *size = (DWORD)wcslen(name);
    return TRUE;
}
BOOL WINAPI test_CloseHandle(HANDLE h) { (void)h; return TRUE; }

/* 可控的窗口探测替身：所有显示器/矩形/标题/进程名都来自 g_wins。 */
bool guard_plat_probe_window(HWND hwnd, struct guard_window_probe* out) {
    struct fake_window* w = find_win(hwnd);
    if (out == NULL) return false;
    ZeroMemory(out, sizeof(*out));
    if (w == NULL || !w->exists) return false;
    out->hwnd = w->hwnd;
    out->pid = w->pid;
    StringCchCopyW(out->exe, ARRAYSIZE(out->exe), w->exe);
    StringCchCopyW(out->title, ARRAYSIZE(out->title), w->title);
    StringCchCopyW(out->cls, ARRAYSIZE(out->cls), L"FakeWindow");
    out->rect = w->rect;
    out->monitor_rect = w->monitor_rect;
    out->work_rect = w->monitor_rect;
    StringCchCopyW(out->monitor_dev, ARRAYSIZE(out->monitor_dev), L"FAKE_DISPLAY");
    out->dpi = w->dpi;
    out->valid = w->valid;
    out->visible = w->valid;
    out->iconic = false;
    out->tool = false;
    out->cloaked = false;
    out->zoomed = w->zoomed;
    out->rect_ok = true;
    out->monitor_ok = w->monitor_ok;
    return true;
}
void guard_plat_enum_probes(guard_probe_cb cb, void* user) {
    for (int i = 0; i < g_win_count; i++) {
        if (!g_wins[i].exists) continue;
        struct guard_window_probe p;
        if (guard_plat_probe_window(g_wins[i].hwnd, &p)) {
            if (!cb(&p, user)) break;
        }
    }
}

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
static struct context* g_inject_stop_ctx = NULL;
static bool g_inject_trigger_stop = false;

bool do_inject_anti_capture(DWORD pid, HWND hwnd, DWORD affinity,
                            struct inject_context* inject_ctx, DWORD* out_err) {
    (void)inject_ctx;
    if (g_inject_count < (int)(sizeof(g_inject) / sizeof(g_inject[0]))) {
        g_inject[g_inject_count].pid = pid;
        g_inject[g_inject_count].hwnd = hwnd;
        g_inject[g_inject_count].affinity = affinity;
        g_inject_count++;
    }
    if (g_inject_trigger_stop && affinity != WDA_NONE && g_inject_stop_ctx != NULL) {
        g_inject_trigger_stop = false;
        guard_disarm_all(g_inject_stop_ctx); /* 模拟停止全部发生在旧作业执行途中 */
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
static int g_force_balloon_count = 0;
static wchar_t g_balloon_text[256];
static void record_balloon(const wchar_t* text) {
    g_balloon_count++;
    if (text) StringCchCopyW(g_balloon_text, ARRAYSIZE(g_balloon_text), text);
    else g_balloon_text[0] = 0;
}
void notify_balloon_async(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)flags;
    record_balloon(text);
}
void notify_balloon_async_force(struct context* ctx, const wchar_t* title, const wchar_t* text, DWORD flags) {
    (void)ctx; (void)title; (void)flags;
    g_force_balloon_count++;
    record_balloon(text);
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
    g_force_balloon_count = 0;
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
    guard_get_status(&ctx, &st);
    CHECK(st.active == 2 && st.ok == 1 && st.pending == 1 && st.fail == 0,
          "A success and B pending counted separately; B not counted as success");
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

    // U4: closing one ORDINARY target with no fullscreen evidence is a normal
    // close: removed silently, remaining targets stay protected, no fullscreen
    // check prompt and zero balloons.
    reset_calls();
    find_win(wa)->exists = false;
    guard_tick(&ctx);
    CHECK(guard_is_armed(&ctx) && guard_target_count(&ctx) == 2 &&
          !guard_is_target_armed(&ctx, wa) && guard_is_target_armed(&ctx, wb),
          "closed target removed while B and C remain armed");
    {
        struct guard_scope_snapshot close_sc;
        ZeroMemory(&close_sc, sizeof(close_sc));
        guard_get_scope_status(&ctx, &close_sc);
        CHECK(close_sc.kind == GUARD_SCOPE_NONE,
              "U4 ordinary close with no fullscreen window raises no scope check");
    }
    CHECK(g_balloon_count == 0,
          "U4 ordinary close while other targets remain: zero balloons");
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
    CHECK(g_balloon_count == 1 && wcsstr(g_balloon_text, L"已无保护窗口") != NULL &&
          wcsstr(g_balloon_text, L"目标窗口已关闭") != NULL,
          "U4 last target disappearance sends one explicit no-protection balloon");
    {
        struct guard_scope_snapshot gone_sc;
        ZeroMemory(&gone_sc, sizeof(gone_sc));
        guard_get_scope_status(&ctx, &gone_sc);
        CHECK(gone_sc.kind == GUARD_SCOPE_NO_WINDOWS,
              "U4 last target gone keeps NO_WINDOWS scope until user stops/re-applies");
    }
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

    // ---- 全屏显示模式判定：几何、副屏在左、不同缩放、混合缩放容错 ----
    {
        RECT mon = { 0, 0, 1920, 1080 };
        RECT full = { 0, 0, 1920, 1080 };
        RECT maxr = { 0, 0, 1920, 1040 };
        RECT norm = { 100, 100, 900, 700 };
        RECT lmon = { -1920, 0, 0, 1080 };
        RECT lfull = { -1920, 0, 0, 1080 };
        RECT lnorm = { -1820, 100, -1020, 700 };
        RECT rmon = { 1920, 0, 3840, 1080 };
        RECT rfull = { 1920, 0, 3840, 1080 };
        RECT rtol = { 1922, 1, 3838, 1080 };
        RECT rbad = { 1940, 0, 3840, 1080 };
        CHECK(guard_classify_window_rect(&full, &mon, false, true, true) == GUARD_DISPLAY_FULLSCREEN,
              "primary screen borderless fullscreen recognized");
        CHECK(guard_classify_window_rect(&maxr, &mon, true, true, true) == GUARD_DISPLAY_MAXIMIZED,
              "maximized window is not treated as fullscreen");
        CHECK(guard_classify_window_rect(&full, &mon, true, true, true) == GUARD_DISPLAY_MAXIMIZED,
              "zoomed window covering monitor (auto-hide taskbar) stays maximized");
        CHECK(guard_classify_window_rect(&norm, &mon, false, true, true) == GUARD_DISPLAY_NORMAL,
              "normal window is normal");
        CHECK(guard_classify_window_rect(&full, &mon, false, false, true) == GUARD_DISPLAY_UNKNOWN &&
              guard_classify_window_rect(&full, &mon, false, true, false) == GUARD_DISPLAY_UNKNOWN,
              "missing rect or monitor info is unknown, not guessed");
        CHECK(guard_classify_window_rect(&lfull, &lmon, false, true, true) == GUARD_DISPLAY_FULLSCREEN &&
              guard_classify_window_rect(&lnorm, &lmon, false, true, true) == GUARD_DISPLAY_NORMAL,
              "secondary monitor on the left with negative coordinates classified per its own monitor");
        CHECK(guard_classify_window_rect(&rfull, &rmon, false, true, true) == GUARD_DISPLAY_FULLSCREEN &&
              guard_classify_window_rect(&rtol, &rmon, false, true, true) == GUARD_DISPLAY_FULLSCREEN &&
              guard_classify_window_rect(&rbad, &rmon, false, true, true) == GUARD_DISPLAY_NORMAL,
              "right monitor and 2px tolerance; larger gap is not fullscreen");
        /* 100%/150% 混合缩放只改变 DPI/逻辑坐标，物理像素矩形判定保持一致 */
        {
            struct guard_window_probe p;
            HWND hm = add_fake_window(600, 25);
            set_fake_monitor(hm, 1920, 0, 3840, 1080, 144);
            set_fake_scope(hm, L"mix.exe", L"Mix", GUARD_DISPLAY_FULLSCREEN);
            CHECK(guard_plat_probe_window(hm, &p) && p.dpi == 144 && p.monitor_ok,
                  "mixed-DPI probe keeps physical monitor rect and DPI");
            CHECK(guard_classify_window_rect(&p.rect, &p.monitor_rect, p.zoomed, p.rect_ok, p.monitor_ok) ==
                  GUARD_DISPLAY_FULLSCREEN, "mixed-DPI fullscreen on right monitor classified");
        }
    }

    // ---- 全屏范围状态机：原窗/另窗/关闭/重名/停用/迟到结果 ----
    {
        HWND sA = add_fake_window(400, 20);
        HWND sB = add_fake_window(400, 21);
        HWND sC = add_fake_window(401, 22);
        HWND sU = add_fake_window(402, 23);
        set_fake_scope(sA, L"browser.exe", L"文档 A", GUARD_DISPLAY_NORMAL);
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_NORMAL);
        set_fake_scope(sC, L"notes.exe", L"笔记 C", GUARD_DISPLAY_NORMAL);
        set_fake_scope(sU, L"other.exe", L"无关全屏", GUARD_DISPLAY_FULLSCREEN);
        struct context sctx;
        struct guard_scope_snapshot sc;
        ZeroMemory(&sctx, sizeof(sctx));
        InitializeCriticalSection(&sctx.guard.lock);
        sctx.guard.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        sctx.guard.idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        reset_calls();
        CHECK(guard_arm_window(&sctx, sA) && guard_arm_window(&sctx, sC),
              "scope setup arms A and C");
        guard_run_pending(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0,
              "no scope alert while unrelated app is fullscreen and targets are normal");

        reset_calls();
        guard_tick(&sctx);
        CHECK(g_balloon_count == 0, "unrelated fullscreen triggers no balloon");
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE, "unrelated fullscreen is ignored");

        set_fake_scope(sA, L"browser.exe", L"文档 A", GUARD_DISPLAY_FULLSCREEN);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0,
              "original window entering fullscreen is a normal switch with zero alert");

        set_fake_scope(sA, L"browser.exe", L"文档 A", GUARD_DISPLAY_MAXIMIZED);
        reset_calls();
        guard_tick(&sctx);
        CHECK(g_balloon_count == 0, "ordinary maximize triggers no scope alert");
        set_fake_scope(sA, L"browser.exe", L"文档 A", GUARD_DISPLAY_NORMAL);

        // A still exists, another window B of the same app goes fullscreen.
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_FULLSCREEN);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_UNJOINED_FULLSCREEN && sc.candidate_hwnd == sB &&
              sc.source_hwnd == sA && sc.event_id == 1,
              "other-window fullscreen reports unjoined candidate without changing roster");
        CHECK(g_balloon_count == 1 && g_force_balloon_count == 1 &&
              wcsstr(g_balloon_text, L"全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。") != NULL,
              "unjoined fullscreen reminds once with actionable text via event-forced balloon");
        CHECK(guard_target_count(&sctx) == 2 && !guard_is_target_armed(&sctx, sB),
              "candidate is never auto-added");
        DWORD event1 = sc.event_id;
        for (int i = 0; i < 3; i++) {
            reset_calls();
            guard_tick(&sctx);
            guard_get_scope_status(&sctx, &sc);
            CHECK(g_balloon_count == 0 && sc.event_id == event1 && sc.kind == GUARD_SCOPE_UNJOINED_FULLSCREEN,
                  "continuous same anomaly stays one event and does not re-alert");
        }

        // Resolve then recur: same candidate becomes a new anomaly.
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_NORMAL);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0, "anomaly resolves silently");
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_FULLSCREEN);
        DWORD recur_start = GetTickCount();
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_UNJOINED_FULLSCREEN && sc.event_id == event1 + 1 && g_balloon_count == 1 &&
              g_force_balloon_count == 1 && (DWORD)(GetTickCount() - recur_start) < 60000,
              "recurrence within 60s produces a new event and forced balloon (not swallowed by same-text dedupe)");

        // U4: A closes while C remains and unlisted B is a NORMAL same-app window:
        // no fullscreen evidence -> silent ordinary close, B stays manual.
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_NORMAL);
        guard_tick(&sctx);
        find_win(sA)->exists = false;
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE &&
              guard_is_armed(&sctx) && guard_target_count(&sctx) == 1 && guard_is_target_armed(&sctx, sC) &&
              !guard_is_target_armed(&sctx, sB),
              "U4 closed A removed silently, C kept, replacement B still manual");
        CHECK(g_balloon_count == 0 && g_force_balloon_count == 0,
              "U4 ordinary close with normal replacement: zero fullscreen balloons");

        // Fullscreen evidence on replacement B after the close still alerts once.
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_FULLSCREEN);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_ORIGINAL_CLOSED && sc.source_hwnd == sA &&
              sc.candidate_hwnd == sB && g_balloon_count == 1 && g_force_balloon_count == 1 &&
              wcsstr(g_balloon_text, L"原窗口已关闭。请核对全屏窗口") != NULL,
              "U4 fullscreen replacement after close alerts once with check wording");
        DWORD closed_event = sc.event_id;
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(g_balloon_count == 0 && sc.kind == GUARD_SCOPE_ORIGINAL_CLOSED && sc.event_id == closed_event,
              "closed-window reminder persists without repeating");
        // Evidence disappears: scope clears silently.
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_NORMAL);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0,
              "U4 resolved fullscreen evidence clears scope without balloon");

        // Manual add resolves the closed-window check.
        reset_calls();
        CHECK(guard_arm_window(&sctx, sB), "manual add B succeeds");
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0,
              "manual add clears closed-window check without extra alert");
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_FULLSCREEN);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0,
              "listed window itself fullscreen after manual add is normal");
        set_fake_scope(sB, L"browser.exe", L"视频 B", GUARD_DISPLAY_NORMAL);

        // Monitor info unavailable for a listed window -> explicit unconfirmed state.
        find_win(sC)->monitor_ok = false;
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_UNCERTAIN && sc.source_hwnd == sC &&
              g_balloon_count == 1 && wcsstr(g_balloon_text, L"全屏待确认。请核对当前窗口。") != NULL,
              "unavailable monitor info yields explicit unconfirmed reminder");
        find_win(sC)->monitor_ok = true;
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0, "unconfirmed clears after info recovers");

        // User stops all: scope clears; later ticks/alerts cannot resurrect it.
        find_win(sC)->monitor_ok = false;
        guard_tick(&sctx);
        reset_calls();
        CHECK(guard_disarm_all(&sctx), "stop all during scope anomaly");
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && !guard_is_armed(&sctx) && g_balloon_count == 0,
              "stop all clears pending scope without blaming user stop as anomaly");
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_NONE && g_balloon_count == 0, "old scope cannot revive after stop");
        find_win(sC)->monitor_ok = true;

        // Duplicate same-app listed windows -> cannot determine ownership.
        HWND d1 = add_fake_window(500, 26);
        HWND d2 = add_fake_window(500, 27);
        HWND e1 = add_fake_window(500, 28);
        set_fake_scope(d1, L"dup.exe", L"同名窗口", GUARD_DISPLAY_NORMAL);
        set_fake_scope(d2, L"dup.exe", L"同名窗口", GUARD_DISPLAY_NORMAL);
        set_fake_scope(e1, L"dup.exe", L"同名窗口", GUARD_DISPLAY_NORMAL);
        reset_calls();
        CHECK(guard_arm_window(&sctx, d1) && guard_arm_window(&sctx, d2), "arm two same-name windows");
        set_fake_scope(e1, L"dup.exe", L"同名窗口", GUARD_DISPLAY_FULLSCREEN);
        reset_calls();
        guard_tick(&sctx);
        guard_get_scope_status(&sctx, &sc);
        CHECK(sc.kind == GUARD_SCOPE_UNCERTAIN && sc.candidate_hwnd == e1 && g_balloon_count == 1 &&
              wcsstr(g_balloon_text, L"全屏待确认。请核对当前窗口。") != NULL,
              "multiple same-app listed windows make ownership unconfirmed");
        CHECK(guard_target_count(&sctx) == 2 && !guard_is_target_armed(&sctx, e1),
              "uncertain candidate is not auto-added and valid roster unchanged");

        // Late injection result after user stop must not resurrect success.
        find_win(sA)->exists = true;
        set_fake_scope(sA, L"browser.exe", L"文档 A", GUARD_DISPLAY_NORMAL);
        set_fake_scope(e1, L"dup.exe", L"同名窗口", GUARD_DISPLAY_NORMAL);
        guard_disarm_all(&sctx);
        reset_calls();
        g_inject_stop_ctx = &sctx;
        g_inject_trigger_stop = true;
        CHECK(guard_arm_window(&sctx, sA), "arm A before simulated in-flight stop");
        guard_run_pending(&sctx);   /* capture job runs, user stop happens mid-flight */
        guard_get_status(&sctx, &st);
        CHECK(!guard_is_armed(&sctx) && st.active == 0 && st.ok == 0,
              "in-flight success after stop is discarded");
        guard_run_pending(&sctx);   /* release job still completes */
        CHECK(has_inject(400, sA, WDA_NONE), "stop still releases the target");
        g_inject_stop_ctx = NULL;
        g_inject_trigger_stop = false;

        if (sctx.guard.wake) CloseHandle(sctx.guard.wake);
        if (sctx.guard.idle) CloseHandle(sctx.guard.idle);
        DeleteCriticalSection(&sctx.guard.lock);
    }
    printf("test_guard: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
