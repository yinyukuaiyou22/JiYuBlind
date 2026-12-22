// Regression test for payload.c multi-window guard behavior.
// Compiles payload.c into the test binary and calls JybMaintain directly on
// windows owned by this test process.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "../NoMoreCapture-main/payload/payload.c"

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } } while (0)

static DWORD affinity_of(HWND hwnd) {
    DWORD a = 0xFFFFFFFFu;
    if (!GetWindowDisplayAffinity(hwnd, &a)) return 0xFFFFFFFFu;
    return a;
}

static bool wait_affinity(HWND hwnd, DWORD want, DWORD timeout_ms) {
    DWORD start = GetTickCount();
    for (;;) {
        if (affinity_of(hwnd) == want) return true;
        if ((DWORD)(GetTickCount() - start) >= timeout_ms) return false;
        Sleep(25);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    HINSTANCE inst = GetModuleHandleW(NULL);
    HWND a = CreateWindowExW(0, L"STATIC", L"Fake Window A", WS_POPUP | WS_VISIBLE,
                             50, 50, 200, 120, NULL, NULL, inst, NULL);
    HWND b = CreateWindowExW(0, L"STATIC", L"Fake Window B", WS_POPUP | WS_VISIBLE,
                             300, 50, 200, 120, NULL, NULL, inst, NULL);
    HWND c = CreateWindowExW(0, L"STATIC", L"Fake Window C", WS_POPUP | WS_VISIBLE,
                             550, 50, 200, 120, NULL, NULL, inst, NULL);
    CHECK(a != NULL && b != NULL && c != NULL, "test windows created");
    if (!a || !b || !c) return 1;

    JYB_ARGS args;
    ZeroMemory(&args, sizeof(args));
    CHECK(JybMaintain(NULL) == 0xE0000001u, "null args rejected");
    args.hwnd = 0; args.affinity = WDA_EXCLUDEFROMCAPTURE; args.owner_pid = GetCurrentProcessId();
    CHECK(JybMaintain(&args) == 0xE0000002u, "zero hwnd rejected");

    DWORD err = 0;
    args.hwnd = (ULONGLONG)(ULONG_PTR)a;
    args.affinity = WDA_EXCLUDEFROMCAPTURE;
    err = JybMaintain(&args);
    if (err != 1) printf("INFO JybMaintain(A) returned 0x%lx\n", (unsigned long)err);
    CHECK(err == 1, "protect window A succeeds");
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE, "window A protected");
    CHECK(affinity_of(b) == WDA_NONE && affinity_of(c) == WDA_NONE,
          "other windows not protected by initial apply");

    Sleep(150);
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE, "guard keeps A protected");
    CHECK(affinity_of(b) == WDA_NONE && affinity_of(c) == WDA_NONE,
          "guard does not spread to other windows");

    // Adding B must keep A protected and add B in parallel.
    args.hwnd = (ULONGLONG)(ULONG_PTR)b;
    CHECK(JybMaintain(&args) == 1, "add protection for window B");
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE && affinity_of(b) == WDA_EXCLUDEFROMCAPTURE,
          "A and B protected in parallel");
    CHECK(affinity_of(c) == WDA_NONE, "unselected C stays unprotected");
    Sleep(150);
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE && affinity_of(b) == WDA_EXCLUDEFROMCAPTURE,
          "guard keeps both A and B protected");

    // External reset on one target is repaired without touching the other.
    CHECK(SetWindowDisplayAffinity(a, WDA_NONE) != 0, "reset A affinity for guard test");
    CHECK(wait_affinity(a, WDA_EXCLUDEFROMCAPTURE, 2500), "guard re-applies affinity to A");
    CHECK(affinity_of(b) == WDA_EXCLUDEFROMCAPTURE, "guard keeps B protected after A repair");
    CHECK(affinity_of(c) == WDA_NONE, "guard still leaves C alone");

    // Removing B restores only B; A stays protected and guard stays alive.
    args.hwnd = (ULONGLONG)(ULONG_PTR)b;
    args.affinity = WDA_NONE;
    CHECK(JybMaintain(&args) == 1, "release window B succeeds");
    CHECK(affinity_of(b) == WDA_NONE, "window B restored");
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE, "window A remains protected after B release");
    Sleep(150);
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE && affinity_of(b) == WDA_NONE,
          "guard keeps A while B stays released");
    CHECK(InterlockedCompareExchange(&g_guard_started, 0, 0) != 0,
          "guard thread stays alive while another target is protected");
    CHECK(InterlockedCompareExchange(&g_want_affinity, 0, 0) != 0,
          "guard desire remains while another target is protected");

    // Removing the last target restores it and lets the guard thread exit.
    args.hwnd = (ULONGLONG)(ULONG_PTR)a;
    CHECK(JybMaintain(&args) == 1, "release last window A succeeds");
    CHECK(affinity_of(a) == WDA_NONE, "window A restored");
    for (int i = 0; i < 100 && InterlockedCompareExchange(&g_guard_started, 0, 0) != 0; i++) Sleep(25);
    CHECK(InterlockedCompareExchange(&g_guard_started, 0, 0) == 0, "guard thread exited after last release");
    CHECK(InterlockedCompareExchange(&g_want_affinity, 0, 0) == 0, "guard desire cleared after last release");

    // Removing multiple targets at once works as well.
    args.hwnd = (ULONGLONG)(ULONG_PTR)a;
    args.affinity = WDA_EXCLUDEFROMCAPTURE;
    CHECK(JybMaintain(&args) == 1, "protect A again");
    args.hwnd = (ULONGLONG)(ULONG_PTR)b;
    CHECK(JybMaintain(&args) == 1, "protect B again");
    CHECK(affinity_of(a) == WDA_EXCLUDEFROMCAPTURE && affinity_of(b) == WDA_EXCLUDEFROMCAPTURE,
          "A and B protected again");
    args.hwnd = (ULONGLONG)(ULONG_PTR)a;
    args.affinity = WDA_NONE;
    CHECK(JybMaintain(&args) == 1, "release A");
    args.hwnd = (ULONGLONG)(ULONG_PTR)b;
    CHECK(JybMaintain(&args) == 1, "release B");
    CHECK(affinity_of(a) == WDA_NONE && affinity_of(b) == WDA_NONE, "both windows restored");

    DestroyWindow(a);
    DestroyWindow(b);
    DestroyWindow(c);
    printf("test_payload: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
