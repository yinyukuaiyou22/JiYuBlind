// guard_scope_plat.c —— 全屏范围检测的 Win32 探测层
//
// 只负责采集窗口、所在显示器和 DPI 的客观数据，不做任何归属判断。
// 判断逻辑集中在 guard.c，并由 test_guard.c 用自行构造的探测数据覆盖，
// 因此本文件不需要真实副屏或修改系统缩放即可测试判断规则。
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "guard.h"
#include <dwmapi.h>

typedef UINT(WINAPI* GetDpiForWindowFn)(HWND);

static UINT probe_dpi(HWND hwnd) {
    static GetDpiForWindowFn fn = NULL;
    static int tried = 0;
    if (!tried) {
        tried = 1;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32 != NULL) fn = (GetDpiForWindowFn)(void*)GetProcAddress(user32, "GetDpiForWindow");
    }
    if (fn != NULL && hwnd != NULL) {
        UINT dpi = fn(hwnd);
        if (dpi != 0) return dpi;
    }
    return 96;
}

static void probe_exe_name(DWORD pid, wchar_t* out, size_t cap) {
    HANDLE proc;
    wchar_t path[MAX_PATH] = { 0 };
    DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
    if (out == NULL || cap == 0) return;
    out[0] = L'\0';
    if (pid == 0 || pid == GetCurrentProcessId()) return;
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == NULL) return;
    if (QueryFullProcessImageNameW(proc, 0, path, &n) && n > 0) {
        const wchar_t* base = wcsrchr(path, L'\\');
        StringCchCopyW(out, cap, base != NULL ? base + 1 : path);
    }
    CloseHandle(proc);
}

bool guard_plat_probe_window(HWND hwnd, struct guard_window_probe* out) {
    DWORD pid = 0;
    DWORD cloak = 0;
    HMONITOR monitor;
    MONITORINFOEXW mi;
    RECT rect;

    if (out == NULL) return false;
    ZeroMemory(out, sizeof(*out));
    out->hwnd = hwnd;
    if (hwnd == NULL || !IsWindow(hwnd)) return false;
    GetWindowThreadProcessId(hwnd, &pid);
    out->pid = pid;
    out->visible = IsWindowVisible(hwnd) != 0;
    out->iconic = IsIconic(hwnd) != 0;
    out->tool = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloak, sizeof(cloak))) && cloak != 0) {
        out->cloaked = true;
    }
    GetClassNameW(hwnd, out->cls, (int)(sizeof(out->cls) / sizeof(out->cls[0])) - 1);
    GetWindowTextW(hwnd, out->title, (int)(sizeof(out->title) / sizeof(out->title[0])) - 1);
    if (GetWindowRect(hwnd, &rect)) {
        out->rect = rect;
        out->rect_ok = true;
    }
    monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (monitor != NULL && GetMonitorInfoW(monitor, (MONITORINFO*)&mi)) {
        out->monitor_ok = true;
        out->monitor_rect = mi.rcMonitor;
        out->work_rect = mi.rcWork;
        StringCchCopyW(out->monitor_dev, ARRAYSIZE(out->monitor_dev), mi.szDevice);
    }
    out->dpi = probe_dpi(hwnd);
    out->zoomed = IsZoomed(hwnd) != 0;
    probe_exe_name(pid, out->exe, ARRAYSIZE(out->exe));
    out->valid = out->visible && !out->iconic && !out->tool && !out->cloaked;
    return true;
}

struct guard_enum_probe_ctx {
    guard_probe_cb cb;
    void* user;
};

static BOOL CALLBACK guard_enum_probe_proc(HWND hwnd, LPARAM lparam) {
    struct guard_enum_probe_ctx* c = (struct guard_enum_probe_ctx*)lparam;
    struct guard_window_probe probe;
    if (c == NULL || c->cb == NULL) return TRUE;
    if (!guard_plat_probe_window(hwnd, &probe)) return TRUE;
    if (!c->cb(&probe, c->user)) return FALSE;
    return TRUE;
}

void guard_plat_enum_probes(guard_probe_cb cb, void* user) {
    struct guard_enum_probe_ctx c;
    if (cb == NULL) return;
    c.cb = cb;
    c.user = user;
    EnumWindows(guard_enum_probe_proc, (LPARAM)&c);
}