// telemetry.c —— 本地结构化日志 + 远端上报 + 崩溃转储
//
// 设计约束（和本项目其它模块一致）：
//   1) 纯 C、静态 CRT、不引入第三方库：HTTP 用系统自带 WinHTTP，转储用 dbghelp。
//   2) 所有网络 I/O 只在宿主进程里发生。载荷（payload.c）只写命名管道，
//      绝不从被注入的第三方进程里发网络请求——那既会被杀软当成 C2，也依赖
//      目标进程的网络环境，日志会丢。
//   3) 任何失败都不能影响主功能：队列满了丢日志，管道断了丢日志，上传失败退避重试。
//   4) 本地始终留一份完整 JSONL（诊断包用），远端按模式只要告警/错误。
//
// 目录：%LOCALAPPDATA%\JiYuBlind\logs\telemetry*.jsonl
//       %LOCALAPPDATA%\JiYuBlind\outbox\b*.ndjson（待上传批次）
//
// 上传协议：POST <url>，Content-Type: application/x-ndjson，
//           X-JYB-Key: <key>，body 为本文件里的 JSONL 行。2xx 删批次；
//           400/413/415/422 视为坏批次直接删；401/403/404 等保留并退避重试
//           （通常是密钥或路由配错，修好后积压会自动补传）；5xx/超时重试。

#define _CRT_SECURE_NO_WARNINGS

#include "telemetry.h"
#include <strsafe.h>
#include <shellapi.h>
#include <dbghelp.h>
#include <winhttp.h>
#include "../payload/telemetry_protocol.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "dbghelp.lib")

#define TEL_RING        512
#define TEL_BATCH_MAX   32768
#define TEL_LOG_MAX     (4ull * 1024 * 1024)
#define TEL_OUTBOX_MAX  200
#define TEL_UPLOAD_MAX  (1024 * 1024)
#define TEL_PROC_SLOTS  128

struct tel_ev {
    int  level;
    DWORD pid;
    long a, b, c;
    char ev[40];
    char img[64];
    char msg[160];
};

struct tel_proc {
    DWORD pid;
    char  img[64];
};

static CRITICAL_SECTION g_lock;
static bool             g_ready = false;
static volatile LONG    g_stop = 0;

static HANDLE g_wake = NULL;
static HANDLE g_upload_wake = NULL;
static HANDLE g_writer = NULL;
static HANDLE g_uploader = NULL;
static HANDLE g_listener = NULL;

static int      g_mode = JYB_TEL_MODE_ERRORS;
static wchar_t  g_url[512];
static wchar_t  g_key[128];
static wchar_t  g_root[MAX_PATH];
static wchar_t  g_logdir[MAX_PATH];
static wchar_t  g_outbox[MAX_PATH];
static wchar_t  g_pipe_name[160];
static char     g_sid[24];
static char     g_osver[32];

static HANDLE          g_logfile = INVALID_HANDLE_VALUE;
static unsigned long long g_logsize = 0;

static struct tel_ev g_ring[TEL_RING];
static volatile LONG g_head = 0;
static volatile LONG g_tail = 0;
static volatile LONG g_dropped = 0;

static char  g_batch[TEL_BATCH_MAX];
static DWORD g_batch_len = 0;
static DWORD g_last_flush = 0;
static unsigned long g_batch_seq = 0;

static struct tel_proc g_procs[TEL_PROC_SLOTS];

static LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = NULL;

/* ------------------------------------------------------------------ */
/* 基础工具                                                            */
/* ------------------------------------------------------------------ */

static bool tel_ensure_dir(const wchar_t* p) {
    if (CreateDirectoryW(p, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static void tel_iso_now(char* out, size_t cap) {
    SYSTEMTIME st;
    GetSystemTime(&st);
    StringCchPrintfA(out, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                     (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                     (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
                     (unsigned)st.wMilliseconds);
}

static void tel_json_esc(const char* src, char* dst, size_t cap) {
    size_t o = 0;
    if (cap == 0) return;
    for (; src != NULL && *src != '\0' && o + 2 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        }
        else if (c < 0x20) {
            dst[o++] = ' ';
        }
        else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static void tel_w_to_utf8(const wchar_t* src, char* dst, int cap) {
    if (cap <= 0) return;
    dst[0] = '\0';
    if (src == NULL) return;
    if (WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL) <= 0) {
        dst[0] = '\0';
    }
}

static void tel_read_osver(void) {
    /* 不用 GetVersionEx（会被兼容层改动），直接问 ntdll 的真实版本 */
    typedef struct {
        DWORD dwOSVersionInfoSize;
        DWORD dwMajorVersion;
        DWORD dwMinorVersion;
        DWORD dwBuildNumber;
        DWORD dwPlatformId;
        WCHAR szCSDVersion[128];
    } TEL_OSVER;
    typedef LONG(WINAPI* TEL_RTLGETVERSION)(TEL_OSVER*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    TEL_OSVER vi;

    ZeroMemory(&vi, sizeof(vi));
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (ntdll != NULL) {
        TEL_RTLGETVERSION fn = (TEL_RTLGETVERSION)(void*)GetProcAddress(ntdll, "RtlGetVersion");
        if (fn != NULL && fn(&vi) == 0) {
            StringCchPrintfA(g_osver, sizeof(g_osver), "%lu.%lu.%lu",
                             (unsigned long)vi.dwMajorVersion,
                             (unsigned long)vi.dwMinorVersion,
                             (unsigned long)vi.dwBuildNumber);
            return;
        }
    }
    StringCchCopyA(g_osver, sizeof(g_osver), "unknown");
}

/* ------------------------------------------------------------------ */
/* 本地日志文件                                                        */
/* ------------------------------------------------------------------ */

static void tel_log_open(void) {
    wchar_t p[MAX_PATH];
    LARGE_INTEGER sz;
    StringCchPrintfW(p, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    g_logfile = CreateFileW(p, FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    g_logsize = 0;
    if (g_logfile != INVALID_HANDLE_VALUE && GetFileSizeEx(g_logfile, &sz)) {
        g_logsize = (unsigned long long)sz.QuadPart;
    }
}

static void tel_log_rotate(void) {
    wchar_t base[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    if (g_logsize < TEL_LOG_MAX) return;
    if (g_logfile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logfile);
        g_logfile = INVALID_HANDLE_VALUE;
    }
    StringCchPrintfW(base, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    StringCchPrintfW(a, MAX_PATH, L"%s\\telemetry.3.jsonl", g_logdir);
    DeleteFileW(a);
    for (int i = 2; i >= 1; i--) {
        StringCchPrintfW(a, MAX_PATH, L"%s\\telemetry.%d.jsonl", g_logdir, i);
        StringCchPrintfW(b, MAX_PATH, L"%s\\telemetry.%d.jsonl", g_logdir, i + 1);
        MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
    }
    StringCchPrintfW(a, MAX_PATH, L"%s\\telemetry.1.jsonl", g_logdir);
    MoveFileExW(base, a, MOVEFILE_REPLACE_EXISTING);
    g_logsize = 0;
    tel_log_open();
}

static void tel_log_write(const char* buf, DWORD len) {
    DWORD written = 0;
    if (g_logfile == INVALID_HANDLE_VALUE) return;
    if (!WriteFile(g_logfile, buf, len, &written, NULL)) return;
    g_logsize += written;
}

/* 崩溃处理器专用：不走锁和环形队列，直接以追加方式写一行 */
static void tel_crash_append(const char* line) {
    wchar_t p[MAX_PATH];
    HANDLE f;
    DWORD written = 0;
    StringCchPrintfW(p, MAX_PATH, L"%s\\telemetry.jsonl", g_logdir);
    f = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    WriteFile(f, line, (DWORD)lstrlenA(line), &written, NULL);
    CloseHandle(f);
}

/* ------------------------------------------------------------------ */
/* 上传批次                                                            */
/* ------------------------------------------------------------------ */

static void tel_outbox_trim(void) {
    WIN32_FIND_DATAW fd;
    HANDLE h;
    wchar_t pattern[MAX_PATH];
    wchar_t oldest[MAX_PATH] = { 0 };
    int count = 0;

    StringCchPrintfW(pattern, MAX_PATH, L"%s\\*.ndjson", g_outbox);
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        count++;
        if (oldest[0] == L'\0' || wcscmp(fd.cFileName, oldest) < 0) {
            StringCchCopyW(oldest, MAX_PATH, fd.cFileName);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (count >= TEL_OUTBOX_MAX && oldest[0] != L'\0') {
        wchar_t p[MAX_PATH];
        StringCchPrintfW(p, MAX_PATH, L"%s\\%s", g_outbox, oldest);
        DeleteFileW(p);
    }
}

static void tel_batch_flush(void) {
    int attempt;
    if (g_batch_len == 0) return;
    for (attempt = 0; attempt < 20; attempt++) {
        wchar_t p[MAX_PATH];
        HANDLE f;
        DWORD written = 0;
        StringCchPrintfW(p, MAX_PATH, L"%s\\b%010llu_%04lu.ndjson", g_outbox,
                         (unsigned long long)GetTickCount64(), g_batch_seq++);
        f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS) continue;
            break;
        }
        WriteFile(f, g_batch, g_batch_len, &written, NULL);
        CloseHandle(f);
        g_batch_len = 0;
        g_last_flush = GetTickCount();
        if (g_upload_wake != NULL) SetEvent(g_upload_wake);
        tel_outbox_trim();
        return;
    }
    /* 写不出去就丢：队列可以少数据，不能无限涨内存 */
    g_batch_len = 0;
}

/* ------------------------------------------------------------------ */
/* 事件入队与格式化                                                    */
/* ------------------------------------------------------------------ */

static void tel_enqueue(int level, DWORD pid, const char* ev, const char* img,
                        const char* msg, long a, long b, long c) {
    struct tel_ev e;
    LONG head;

    if (!g_ready) return;
    if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) return;

    ZeroMemory(&e, sizeof(e));
    e.level = level;
    e.pid = pid;
    e.a = a;
    e.b = b;
    e.c = c;
    StringCchCopyA(e.ev, sizeof(e.ev), ev != NULL ? ev : "");
    StringCchCopyA(e.img, sizeof(e.img), img != NULL ? img : "");
    StringCchCopyA(e.msg, sizeof(e.msg), msg != NULL ? msg : "");

    EnterCriticalSection(&g_lock);
    head = g_head;
    if ((LONG)(head - g_tail) >= TEL_RING) {
        InterlockedIncrement(&g_dropped);
        LeaveCriticalSection(&g_lock);
        return;
    }
    g_ring[(LONG)((unsigned long)head % TEL_RING)] = e;
    g_head = head + 1;
    LeaveCriticalSection(&g_lock);

    if (g_wake != NULL) SetEvent(g_wake);
}

void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c) {
    tel_enqueue(level, GetCurrentProcessId(), ev, img, msg, a, b, c);
}

static void tel_emit(const struct tel_ev* e) {
    char t[40];
    char ev[96];
    char img[160];
    char msg[320];
    char line[768];
    DWORD len;
    size_t need;

    tel_iso_now(t, sizeof(t));
    tel_json_esc(e->ev, ev, sizeof(ev));
    tel_json_esc(e->img, img, sizeof(img));
    tel_json_esc(e->msg, msg, sizeof(msg));

    StringCchPrintfA(line, sizeof(line),
        "{\"t\":\"%s\",\"sid\":\"%s\",\"ver\":\"" JYB_VERSION_STR "\","
        "\"os\":\"%s\",\"arch\":\"%s\",\"comp\":\"H\",\"ev\":\"%s\",\"lvl\":%d,"
        "\"pid\":%lu,\"img\":\"%s\",\"a\":%ld,\"b\":%ld,\"c\":%ld,\"msg\":\"%s\"}\r\n",
        t, g_sid, g_osver, (sizeof(void*) == 8 ? "x64" : "x86"), ev, e->level,
        (unsigned long)e->pid, img, e->a, e->b, e->c, msg);

    len = (DWORD)lstrlenA(line);
    need = len;

    tel_log_rotate();
    tel_log_write(line, len);

    if (g_mode == JYB_TEL_MODE_OFF) return;
    if (g_mode == JYB_TEL_MODE_ERRORS && e->level < TEL_LVL_WARN) return;
    if ((size_t)g_batch_len + need > (size_t)TEL_BATCH_MAX) tel_batch_flush();
    if (need <= (size_t)TEL_BATCH_MAX - (size_t)g_batch_len) {
        memcpy(g_batch + g_batch_len, line, need);
        g_batch_len += len;
    }
}

static void tel_drain(void) {
    for (;;) {
        struct tel_ev e;
        EnterCriticalSection(&g_lock);
        if (g_tail == g_head) {
            LeaveCriticalSection(&g_lock);
            break;
        }
        e = g_ring[(LONG)((unsigned long)g_tail % TEL_RING)];
        g_tail++;
        LeaveCriticalSection(&g_lock);
        tel_emit(&e);
    }
    if (g_batch_len > 0 && (DWORD)(GetTickCount() - g_last_flush) >= 2000) {
        tel_batch_flush();
    }
}

static DWORD WINAPI tel_writer_proc(LPVOID param) {
    (void)param;
    for (;;) {
        WaitForSingleObject(g_wake, 1000);
        tel_drain();
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
    }
    tel_drain();
    tel_batch_flush();
    return 0;
}

/* ------------------------------------------------------------------ */
/* 远端上传（WinHTTP）                                                  */
/* ------------------------------------------------------------------ */

static int tel_http_post(const void* body, DWORD len) {
    URL_COMPONENTS uc;
    wchar_t host[256];
    wchar_t path[1024];
    wchar_t headers[640];
    wchar_t sidw[64];
    HINTERNET session = NULL;
    HINTERNET conn = NULL;
    HINTERNET req = NULL;
    DWORD status = 0;
    DWORD slen = sizeof(status);
    BOOL ok;
    int result = 0;

    ZeroMemory(&uc, sizeof(uc));
    ZeroMemory(host, sizeof(host));
    ZeroMemory(path, sizeof(path));
    host[0] = L'\0';
    path[0] = L'\0';
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)(sizeof(host) / sizeof(host[0])) - 1;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)(sizeof(path) / sizeof(path[0])) - 1;

    if (!WinHttpCrackUrl(g_url, 0, 0, &uc)) return 0;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return -1;

    sidw[0] = L'\0';
    MultiByteToWideChar(CP_UTF8, 0, g_sid, -1, sidw, (int)(sizeof(sidw) / sizeof(sidw[0])));
    StringCchPrintfW(headers, sizeof(headers) / sizeof(headers[0]),
                     L"Content-Type: application/x-ndjson\r\nX-JYB-Key: %s\r\nX-JYB-Sid: %s\r\n",
                     g_key, sidw);

    session = WinHttpOpen(L"JiYuBlind/" JYB_VERSION_WSTR, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == NULL) return 0;
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000);

    conn = WinHttpConnect(session, host, (WORD)uc.nPort, 0);
    if (conn == NULL) goto done;

    req = WinHttpOpenRequest(conn, L"POST",
                             path[0] != L'\0' ? path : L"/",
                             NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0);
    if (req == NULL) goto done;

    ok = WinHttpSendRequest(req, headers, (DWORD)-1L,
                            (LPVOID)body, len, len, 0);
    if (!ok) goto done;
    ok = WinHttpReceiveResponse(req, NULL);
    if (!ok) goto done;

    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             NULL, &status, &slen, NULL)) {
        goto done;
    }

    if (status >= 200 && status < 300) {
        result = 1;
    }
    else if (status == 400 || status == 413 || status == 415 || status == 422) {
        result = -1;   /* 请求本身有问题：重试也没有意义，删批次避免堵住队列 */
    }
    else if (status >= 400 && status < 500) {
        /* 401/403/404 之类通常是密钥或路由配错：保留批次，退避重试等修好再接 */
        result = 0;
    }
    else {
        result = 0;
    }

done:
    if (req != NULL) WinHttpCloseHandle(req);
    if (conn != NULL) WinHttpCloseHandle(conn);
    if (session != NULL) WinHttpCloseHandle(session);
    return result;
}

static int tel_upload_file(const wchar_t* path) {
    HANDLE f;
    LARGE_INTEGER sz;
    char* buf;
    DWORD got = 0;
    int rc;

    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > TEL_UPLOAD_MAX) {
        CloseHandle(f);
        return -1;
    }
    buf = (char*)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sz.QuadPart);
    if (buf == NULL) {
        CloseHandle(f);
        return 0;
    }
    if (!ReadFile(f, buf, (DWORD)sz.QuadPart, &got, NULL) || got == 0) {
        HeapFree(GetProcessHeap(), 0, buf);
        CloseHandle(f);
        return 0;
    }
    CloseHandle(f);

    rc = tel_http_post(buf, got);
    HeapFree(GetProcessHeap(), 0, buf);
    return rc;
}

static DWORD WINAPI tel_uploader_proc(LPVOID param) {
    DWORD backoff_until = 0;
    int fails = 0;
    (void)param;

    for (;;) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        wchar_t pattern[MAX_PATH];
        int sent = 0;
        bool failed = false;

        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
        WaitForSingleObject(g_upload_wake, 15000);
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
        if (g_mode == JYB_TEL_MODE_OFF || g_url[0] == L'\0') continue;
        if (backoff_until != 0 && (long)(GetTickCount() - backoff_until) < 0) continue;

        StringCchPrintfW(pattern, MAX_PATH, L"%s\\*.ndjson", g_outbox);
        h = FindFirstFileW(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            wchar_t p[MAX_PATH];
            int rc;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            StringCchPrintfW(p, MAX_PATH, L"%s\\%s", g_outbox, fd.cFileName);
            rc = tel_upload_file(p);
            if (rc == 1 || rc == -1) {
                DeleteFileW(p);
                sent++;
                fails = 0;
            }
            else {
                failed = true;
                break;
            }
        } while (sent < 6 && FindNextFileW(h, &fd));
        FindClose(h);

        if (failed) {
            DWORD delay;
            fails++;
            delay = 5000u << (fails > 6 ? 6 : fails);
            if (delay > 300000u) delay = 300000u;
            backoff_until = GetTickCount() + delay;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 载荷上报：命名管道                                                   */
/* ------------------------------------------------------------------ */

static bool tel_pid_known(DWORD pid) {
    bool found = false;
    int i;
    if (pid == 0) return false;
    EnterCriticalSection(&g_lock);
    for (i = 0; i < TEL_PROC_SLOTS; i++) {
        if (g_procs[i].pid == pid) { found = true; break; }
    }
    LeaveCriticalSection(&g_lock);
    return found;
}

static void tel_proc_img(DWORD pid, char* out, size_t cap) {
    int i;
    out[0] = '\0';
    EnterCriticalSection(&g_lock);
    for (i = 0; i < TEL_PROC_SLOTS; i++) {
        if (g_procs[i].pid == pid) {
            StringCchCopyA(out, cap, g_procs[i].img);
            break;
        }
    }
    LeaveCriticalSection(&g_lock);
}

void tel_img_of(DWORD pid, char* out, int cap) {
    if (out == NULL || cap <= 0) return;
    if (!g_ready) { out[0] = '\0'; return; }
    tel_proc_img(pid, out, (size_t)cap);
}

void tel_note_process(DWORD pid) {
    char img[64];
    int slot = -1;
    int free_slot = -1;
    int i;
    HANDLE h;

    if (pid == 0 || !g_ready) return;
    img[0] = '\0';
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h != NULL) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            const wchar_t* base = wcsrchr(path, L'\\');
            tel_w_to_utf8(base != NULL ? base + 1 : path, img, sizeof(img));
        }
        CloseHandle(h);
    }

    EnterCriticalSection(&g_lock);
    for (i = 0; i < TEL_PROC_SLOTS; i++) {
        if (g_procs[i].pid == pid) { slot = i; break; }
        if (g_procs[i].pid == 0 && free_slot < 0) free_slot = i;
    }
    if (slot < 0) {
        /* 先占空槽；真满了再按 pid 取模覆盖，保证不会无限增长 */
        slot = (free_slot >= 0) ? free_slot : (int)(pid % TEL_PROC_SLOTS);
    }
    g_procs[slot].pid = pid;
    StringCchCopyA(g_procs[slot].img, sizeof(g_procs[slot].img), img);
    LeaveCriticalSection(&g_lock);
}

static void tel_map_payload(const jyb_tel_rec* r) {
    char img[64];
    char msg[96];
    int level = TEL_LVL_INFO;
    const char* ev = "payload.event";

    tel_proc_img(r->pid, img, sizeof(img));

    switch (r->code) {
    case JYB_TEL_START:
        ev = "payload.start";
        StringCchPrintfA(msg, sizeof(msg), "guard started affinity=%lu", (unsigned long)r->a);
        break;
    case JYB_TEL_MAINTAIN:
        ev = "payload.maintain";
        level = (r->b != 0) ? TEL_LVL_INFO : TEL_LVL_ERR;
        StringCchPrintfA(msg, sizeof(msg), "affinity=%lu ok=%lu err=%lu",
                         (unsigned long)r->a, (unsigned long)r->b, (unsigned long)r->c);
        break;
    case JYB_TEL_HOOK_OK:
        ev = "payload.hook";
        msg[0] = '\0';
        break;
    case JYB_TEL_HOOK_FAIL:
        ev = "payload.hook_fail";
        level = TEL_LVL_WARN;
        StringCchPrintfA(msg, sizeof(msg), "SetWinEventHook err=%lu", (unsigned long)r->a);
        break;
    case JYB_TEL_SET_FAIL:
        ev = "payload.set_fail";
        level = TEL_LVL_WARN;
        StringCchPrintfA(msg, sizeof(msg), "err=%lu fail=%lu ok=%lu",
                         (unsigned long)r->a, (unsigned long)r->b, (unsigned long)r->c);
        break;
    case JYB_TEL_OWNER_GONE:
        ev = "payload.owner_gone";
        level = TEL_LVL_WARN;
        msg[0] = '\0';
        break;
    case JYB_TEL_SWEEP:
        ev = "payload.sweep";
        msg[0] = '\0';
        break;
    case JYB_TEL_STOP:
        ev = "payload.stop";
        msg[0] = '\0';
        break;
    default:
        StringCchPrintfA(msg, sizeof(msg), "code=%lu", (unsigned long)r->code);
        break;
    }

    tel_enqueue(level, r->pid, ev, img, msg, (long)r->a, (long)r->b, (long)r->c);
}

static DWORD WINAPI tel_pipe_client(LPVOID param) {
    HANDLE h = (HANDLE)param;
    DWORD pid = 0;
    jyb_tel_rec rec;

    if (!GetNamedPipeClientProcessId(h, &pid) || !tel_pid_known(pid)) {
        DisconnectNamedPipe(h);
        CloseHandle(h);
        return 0;
    }

    for (;;) {
        DWORD got = 0;
        bool bad = false;
        /* 字节模式管道可能半包返回，凑满一条固定记录再解析 */
        while (got < (DWORD)sizeof(rec)) {
            DWORD n = 0;
            if (!ReadFile(h, (char*)&rec + got, (DWORD)sizeof(rec) - got, &n, NULL) || n == 0) {
                bad = true;
                break;
            }
            got += n;
        }
        if (bad) break;
        if (rec.size != (DWORD)sizeof(rec) || rec.version != JYB_TEL_REC_VERSION) continue;
        tel_map_payload(&rec);
    }

    DisconnectNamedPipe(h);
    CloseHandle(h);
    return 0;
}

static DWORD WINAPI tel_listener_proc(LPVOID param) {
    (void)param;
    for (;;) {
        HANDLE h = CreateNamedPipeW(g_pipe_name, PIPE_ACCESS_INBOUND,
                                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                    PIPE_UNLIMITED_INSTANCES, 0, 4096, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
            Sleep(500);
            continue;
        }
        if (!ConnectNamedPipe(h, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(h);
            if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
            continue;
        }
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) {
            CloseHandle(h);
            break;
        }
        {
            HANDLE th = CreateThread(NULL, 0, tel_pipe_client, h, 0, NULL);
            if (th != NULL) CloseHandle(th);
            else CloseHandle(h);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 崩溃转储                                                            */
/* ------------------------------------------------------------------ */

static LONG WINAPI tel_crash_filter(EXCEPTION_POINTERS* ep) {
    SYSTEMTIME st;
    wchar_t dump[MAX_PATH];
    MINIDUMP_EXCEPTION_INFORMATION mei;
    HANDLE f;
    char line[512];

    if (g_ready && InterlockedCompareExchange(&g_stop, 0, 0) == 0) {
        GetLocalTime(&st);
        StringCchPrintfW(dump, MAX_PATH,
                         L"%s\\crash_%lu_%04u%02u%02u_%02u%02u%02u.dmp", g_logdir,
                         (unsigned long)GetCurrentProcessId(),
                         (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                         (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
        f = CreateFileW(dump, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            ZeroMemory(&mei, sizeof(mei));
            mei.ThreadId = GetCurrentThreadId();
            mei.ExceptionPointers = ep;
            mei.ClientPointers = FALSE;
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                              MiniDumpNormal, ep != NULL ? &mei : NULL, NULL, NULL);
            CloseHandle(f);
        }
        StringCchPrintfA(line, sizeof(line),
            "{\"t\":\"\",\"sid\":\"%s\",\"ver\":\"" JYB_VERSION_STR "\",\"comp\":\"H\","
            "\"ev\":\"crash\",\"lvl\":3,\"pid\":%lu,\"code\":%lu,\"addr\":%llu,"
            "\"msg\":\"minidump written\"}\r\n",
            g_sid, (unsigned long)GetCurrentProcessId(),
            (unsigned long)(ep != NULL && ep->ExceptionRecord != NULL
                            ? ep->ExceptionRecord->ExceptionCode : 0),
            (unsigned long long)(ep != NULL && ep->ExceptionRecord != NULL
                                 ? (unsigned long long)(ULONG_PTR)ep->ExceptionRecord->ExceptionAddress : 0));
        tel_crash_append(line);
    }

    if (g_prev_filter != NULL) return g_prev_filter(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

static bool tel_paths_init(void) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        if (GetTempPathW(MAX_PATH, base) == 0) return false;
    }
    StringCchPrintfW(g_root, MAX_PATH, L"%s\\JiYuBlind", base);
    if (!tel_ensure_dir(g_root)) return false;
    StringCchPrintfW(g_logdir, MAX_PATH, L"%s\\logs", g_root);
    StringCchPrintfW(g_outbox, MAX_PATH, L"%s\\outbox", g_root);
    if (!tel_ensure_dir(g_logdir)) return false;
    if (!tel_ensure_dir(g_outbox)) return false;
    StringCchPrintfW(g_pipe_name, sizeof(g_pipe_name) / sizeof(g_pipe_name[0]),
                     JYB_TEL_PIPE_PREFIX L"%lu", (unsigned long)GetCurrentProcessId());
    return true;
}

bool tel_init(const wchar_t* url, const wchar_t* key, int mode) {
    wchar_t env[512];

    if (g_ready) return true;
    InitializeCriticalSection(&g_lock);

    if (!tel_paths_init()) return false;

    StringCchPrintfA(g_sid, sizeof(g_sid), "%08lx%08lx",
                     (unsigned long)GetTickCount(), (unsigned long)GetCurrentProcessId());
    tel_read_osver();

    g_mode = mode;
    if (g_mode < JYB_TEL_MODE_OFF) g_mode = JYB_TEL_MODE_OFF;
    if (g_mode > JYB_TEL_MODE_ALL) g_mode = JYB_TEL_MODE_ALL;

    g_url[0] = L'\0';
    g_key[0] = L'\0';
    if (url != NULL) StringCchCopyW(g_url, sizeof(g_url) / sizeof(g_url[0]), url);
    if (key != NULL) StringCchCopyW(g_key, sizeof(g_key) / sizeof(g_key[0]), key);

    /* 环境变量覆盖：不重新编译就能换端点/切模式，方便调试和灰度 */
    if (GetEnvironmentVariableW(L"JYB_TELEMETRY_URL", env,
                                (DWORD)(sizeof(env) / sizeof(env[0]))) > 0) {
        StringCchCopyW(g_url, sizeof(g_url) / sizeof(g_url[0]), env);
    }
    if (GetEnvironmentVariableW(L"JYB_TELEMETRY_KEY", env,
                                (DWORD)(sizeof(env) / sizeof(env[0]))) > 0) {
        StringCchCopyW(g_key, sizeof(g_key) / sizeof(g_key[0]), env);
    }

    tel_log_open();
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_upload_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake == NULL || g_upload_wake == NULL) return false;

    g_ready = true;
    g_prev_filter = SetUnhandledExceptionFilter(tel_crash_filter);

    g_writer = CreateThread(NULL, 0, tel_writer_proc, NULL, 0, NULL);
    g_uploader = CreateThread(NULL, 0, tel_uploader_proc, NULL, 0, NULL);
    g_listener = CreateThread(NULL, 0, tel_listener_proc, NULL, 0, NULL);

    tel_event(TEL_LVL_INFO, "app.start", "", NULL, g_mode, 0, 0);
    return true;
}

void tel_shutdown(void) {
    if (!g_ready) return;

    tel_event(TEL_LVL_INFO, "app.stop", "", NULL, (long)g_dropped, 0, 0);
    InterlockedExchange(&g_stop, 1);

    if (g_wake != NULL) SetEvent(g_wake);
    if (g_upload_wake != NULL) SetEvent(g_upload_wake);

    /* 监听线程可能正阻塞在 ConnectNamedPipe：自己连一下把它唤醒 */
    {
        HANDLE h = CreateFileW(g_pipe_name, GENERIC_WRITE, 0, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }

    if (g_writer != NULL) {
        WaitForSingleObject(g_writer, 3000);
        CloseHandle(g_writer);
        g_writer = NULL;
    }
    if (g_uploader != NULL) {
        WaitForSingleObject(g_uploader, 3000);
        CloseHandle(g_uploader);
        g_uploader = NULL;
    }
    if (g_listener != NULL) {
        WaitForSingleObject(g_listener, 3000);
        CloseHandle(g_listener);
        g_listener = NULL;
    }
    if (g_wake != NULL) { CloseHandle(g_wake); g_wake = NULL; }
    if (g_upload_wake != NULL) { CloseHandle(g_upload_wake); g_upload_wake = NULL; }
    if (g_logfile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logfile);
        g_logfile = INVALID_HANDLE_VALUE;
    }
    SetUnhandledExceptionFilter(g_prev_filter);
    g_ready = false;
}

/* ------------------------------------------------------------------ */
/* 诊断包                                                              */
/* ------------------------------------------------------------------ */

const wchar_t* tel_get_log_dir(void) { return g_logdir; }
const wchar_t* tel_get_url(void) { return g_url; }
const wchar_t* tel_get_key(void) { return g_key; }
const char* tel_get_sid(void) { return g_sid; }
const char* tel_get_osver(void) { return g_osver; }
int tel_get_mode(void) { return g_mode; }
void tel_wake_writer(void) { if (g_wake != NULL) SetEvent(g_wake); }

void tel_open_log_dir(void) {
    if (g_logdir[0] == L'\0') return;
    ShellExecuteW(NULL, L"open", g_logdir, NULL, NULL, SW_SHOWNORMAL);
}

void tel_export_bundle(HWND owner) {
    wchar_t dir[MAX_PATH];
    wchar_t src[MAX_PATH];
    wchar_t dst[MAX_PATH];
    char envline[512];
    SYSTEMTIME st;
    HANDLE f;
    DWORD written = 0;
    static const wchar_t* names[] = {
        L"telemetry.jsonl", L"telemetry.1.jsonl",
        L"telemetry.2.jsonl", L"telemetry.3.jsonl"
    };

    if (g_root[0] == L'\0') {
        MessageBoxW(owner, L"日志目录尚未初始化。", L"JiYuBlind", MB_OK | MB_ICONWARNING);
        return;
    }

    GetLocalTime(&st);
    StringCchPrintfW(dir, MAX_PATH, L"%s\\diag_%04u%02u%02u_%02u%02u%02u", g_root,
                     (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                     (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
    if (!tel_ensure_dir(dir)) {
        MessageBoxW(owner, L"创建诊断目录失败。", L"JiYuBlind", MB_OK | MB_ICONERROR);
        return;
    }

    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        StringCchPrintfW(src, MAX_PATH, L"%s\\%s", g_logdir, names[i]);
        StringCchPrintfW(dst, MAX_PATH, L"%s\\%s", dir, names[i]);
        CopyFileW(src, dst, FALSE);
    }

    /* 环境快照：只放定位必需的信息，不写窗口标题/路径/用户名 */
    StringCchPrintfW(src, MAX_PATH, L"%s\\env.txt", dir);
    f = CreateFileW(src, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        char url8[1024];
        /* 窄格式串里用 %ls 会触发 C4133，先转 UTF-8 再按 %s 输出。
           不写 log_dir（绝对路径里带 Windows 用户名），只写是否启用远端。 */
        tel_w_to_utf8(g_url[0] != L'\0' ? g_url : L"(unset)", url8, sizeof(url8));
        StringCchPrintfA(envline, sizeof(envline),
            "version=" JYB_VERSION_STR "\r\nos=%s\r\narch=%s\r\npid=%lu\r\n"
            "telemetry_mode=%d\r\nendpoint=%s\r\nsid=%s\r\n",
            g_osver, (sizeof(void*) == 8 ? "x64" : "x86"),
            (unsigned long)GetCurrentProcessId(), g_mode,
            url8, g_sid);
        WriteFile(f, envline, (DWORD)lstrlenA(envline), &written, NULL);
        CloseHandle(f);
    }

    ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
    StringCchPrintfW(dst, MAX_PATH, L"诊断包已导出到：\n%s\n\n把整个文件夹压缩后发给开发者即可。", dir);
    MessageBoxW(owner, dst, L"JiYuBlind - 诊断包", MB_OK | MB_ICONINFORMATION);
}
