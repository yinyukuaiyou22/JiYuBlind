// diag.c —— 增量详细日志 + 环境/保护状态快照的定时上传
//
// 只上传“上次成功上传之后新增”的本地日志行（按 t 时间戳筛选），单包上限 512KB，
// 默认间隔 120 分钟（控制面板可改，0=关闭），失败不推进 checkpoint。
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "diag.h"
#include "guard.h"
#include "net_http.h"
#include "notify.h"
#include "telemetry.h"
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DIAG_MAX_BODY  (512 * 1024)
#define DIAG_MAX_COLLECT (4 * 1024 * 1024)

static HANDLE g_diag_wake = NULL;
static HANDLE g_diag_thread = NULL;
static struct context* g_diag_ctx = NULL;
static volatile LONG g_diag_stop = 0;
static volatile LONG g_diag_force = 0;

static bool diag_ensure_dir(const wchar_t* p) {
    if (CreateDirectoryW(p, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool diag_paths(wchar_t* root, wchar_t* state_ini) {
    wchar_t base[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    StringCchPrintfW(root, MAX_PATH, L"%s\\JiYuBlind", base);
    if (!diag_ensure_dir(root)) return false;
    StringCchPrintfW(state_ini, MAX_PATH, L"%s\\diag_state.ini", root);
    return true;
}

static void diag_iso_now(char* out, size_t cap) {
    SYSTEMTIME st;
    GetSystemTime(&st);
    StringCchPrintfA(out, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                     (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                     (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
                     (unsigned)st.wMilliseconds);
}

static bool read_entire_file(const wchar_t* path, char** out, DWORD* out_len) {
    HANDLE h;
    LARGE_INTEGER sz;
    char* buf;
    DWORD got = 0;
    *out = NULL;
    *out_len = 0;
    h = CreateFileW(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    buf = (char*)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sz.QuadPart);
    if (buf == NULL) { CloseHandle(h); return false; }
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) {
        HeapFree(GetProcessHeap(), 0, buf);
        CloseHandle(h);
        return false;
    }
    CloseHandle(h);
    *out = buf;
    *out_len = got;
    return true;
}

static bool append_buf(char** buf, DWORD* len, DWORD* cap, const char* data, DWORD n) {
    if (n == 0) return true;
    if (*len + n > *cap) {
        DWORD ncap = *cap == 0 ? 65536 : *cap;
        while (ncap < *len + n) {
            if (ncap > DIAG_MAX_COLLECT / 2) { ncap = DIAG_MAX_COLLECT; break; }
            ncap *= 2;
        }
        if (*len + n > ncap) return false;
        char* nb = *buf == NULL
            ? (char*)HeapAlloc(GetProcessHeap(), 0, ncap)
            : (char*)HeapReAlloc(GetProcessHeap(), 0, *buf, ncap);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    return true;
}

/* 从一行 JSON 中取出最早的 "t":"..." 时间戳，写入 out；不是标准事件行返回 false */
static bool line_timestamp(const char* line, DWORD len, char* out, DWORD cap) {
    const char* p;
    DWORD i = 0;
    if (len < 10 || cap < 2) return false;
    p = line;
    for (; i + 5 < len; i++) {
        if (p[i] == '"' && p[i + 1] == 't' && p[i + 2] == '"' && p[i + 3] == ':' && p[i + 4] == '"') {
            DWORD start = i + 5;
            DWORD j = start;
            while (j < len && p[j] != '"' && j - start + 1 < cap) j++;
            if (p[j] != '"') return false;
            memcpy(out, p + start, j - start);
            out[j - start] = '\0';
            return out[0] != '\0';
        }
    }
    return false;
}

static bool diag_build_body(struct context* ctx, char** out_body, DWORD* out_len, DWORD* out_lines, char* out_t, size_t t_cap) {
    wchar_t root[MAX_PATH] = { 0 }, state[MAX_PATH] = { 0 };
    wchar_t logdir[MAX_PATH] = { 0 };
    char last_t[40] = { 0 };
    char now_t[40] = { 0 };
    const wchar_t* names[4] = {
        L"telemetry.3.jsonl", L"telemetry.2.jsonl",
        L"telemetry.1.jsonl", L"telemetry.jsonl"
    };
    char* collected = NULL;
    DWORD col_len = 0, col_cap = 0;
    DWORD line_count = 0;
    char* body = NULL;
    DWORD body_len = 0;
    char snapshot[512];
    struct guard_status_snapshot st;

    if (!diag_paths(root, state)) return false;
    {
        wchar_t last_w[64] = { 0 };
        GetPrivateProfileStringW(L"diag", L"last_t", L"", last_w,
                                 (DWORD)(sizeof(last_w) / sizeof(last_w[0])), state);
        WideCharToMultiByte(CP_UTF8, 0, last_w, -1, last_t, sizeof(last_t), NULL, NULL);
        last_t[sizeof(last_t) - 1] = '\0';
    }
    const wchar_t* ld = tel_get_log_dir();
    if (ld == NULL || ld[0] == L'\0') return false;
    StringCchCopyW(logdir, sizeof(logdir) / sizeof(logdir[0]), ld);

    for (int fi = 0; fi < 4; fi++) {
        wchar_t path[MAX_PATH] = { 0 };
        char* data = NULL;
        DWORD len = 0;
        StringCchPrintfW(path, sizeof(path) / sizeof(path[0]), L"%s\\%ls", logdir, names[fi]);
        if (!read_entire_file(path, &data, &len)) continue;
        DWORD pos = 0;
        while (pos < len) {
            DWORD end = pos;
            while (end < len && data[end] != '\n') end++;
            DWORD line_end = end;
            if (line_end > pos && data[line_end - 1] == '\r') line_end--;
            DWORD line_len = line_end - pos;
            if (line_len > 0 && line_len < 8192) {
                char ts[40] = { 0 };
                if (line_timestamp(data + pos, line_len, ts, sizeof(ts))) {
                    if (last_t[0] == '\0' || strcmp(ts, last_t) > 0) {
                        if (append_buf(&collected, &col_len, &col_cap, data + pos, line_end - pos) &&
                            append_buf(&collected, &col_len, &col_cap, "\n", 1)) {
                            line_count++;
                        }
                    }
                }
            }
            pos = end + 1;
        }
        HeapFree(GetProcessHeap(), 0, data);
        if (col_len > DIAG_MAX_COLLECT) {
            /* 极端情况下只保留最后一段，避免内存无限增长 */
            DWORD keep = DIAG_MAX_COLLECT / 2;
            memmove(collected, collected + (col_len - keep), keep);
            col_len = keep;
        }
    }

    diag_iso_now(now_t, sizeof(now_t));
    if (out_t != NULL && t_cap > 0) {
        StringCchCopyA(out_t, t_cap, now_t);
    }

    ZeroMemory(&st, sizeof(st));
    guard_get_status(ctx, &st);
    {
        StringCchPrintfA(snapshot, sizeof(snapshot),
            "{\"t\":\"%s\",\"sid\":\"%s\",\"ver\":\"" JYB_VERSION_STR "\","
            "\"os\":\"%s\",\"arch\":\"%s\",\"comp\":\"H\",\"ev\":\"diag.snapshot\",\"lvl\":1,"
            "\"pid\":%lu,\"img\":\"\",\"a\":%d,\"b\":%d,\"c\":%d,\"msg\":\"%s\"}\n",
            now_t, tel_get_sid() ? tel_get_sid() : "",
            tel_get_osver() ? tel_get_osver() : "?", (sizeof(void*) == 8 ? "x64" : "x86"),
            (unsigned long)GetCurrentProcessId(),
            ctx && ctx->guard.armed ? 1 : 0,
            ctx ? ctx->prevent_sleep : 0,
            ctx ? ctx->diag_interval_min : 0,
            "diagnostic snapshot");
    }
    body_len = (DWORD)strlen(snapshot);
    DWORD room = DIAG_MAX_BODY > body_len + 1 ? DIAG_MAX_BODY - body_len - 1 : 0;
    const char* tail = collected;
    DWORD tail_len = col_len;
    if (tail_len > room) {
        /* 只保留最近的完整行 */
        DWORD start = col_len - room;
        while (start < col_len && collected[start] != '\n') start++;
        if (start < col_len) start++;
        tail = collected + start;
        tail_len = col_len - start;
    }
    body = (char*)HeapAlloc(GetProcessHeap(), 0, body_len + tail_len + 1);
    if (body == NULL) {
        if (collected) HeapFree(GetProcessHeap(), 0, collected);
        return false;
    }
    memcpy(body, snapshot, body_len);
    if (tail_len > 0) memcpy(body + body_len, tail, tail_len);
    body[body_len + tail_len] = '\0';
    body_len += tail_len;
    if (collected) HeapFree(GetProcessHeap(), 0, collected);
    *out_body = body;
    *out_len = body_len;
    *out_lines = line_count + 1;
    return true;
}

static int diag_get_interval(struct context* ctx) {
    wchar_t buf[32] = { 0 };
    int v;
    if (GetEnvironmentVariableW(L"JYB_DIAG_INTERVAL_MIN", buf,
                                (DWORD)(sizeof(buf) / sizeof(buf[0]))) > 0) {
        v = _wtoi(buf);
        if (v >= 0) return v;
    }
    if (ctx == NULL) return 0;
    return ctx->diag_interval_min;
}

static bool diag_upload_now(struct context* ctx, bool manual) {
    wchar_t state[MAX_PATH] = { 0 }, root[MAX_PATH] = { 0 };
    wchar_t base[512] = { 0 }, url[1024] = { 0 }, headers[512] = { 0 };
    const wchar_t* tel_url = tel_get_url();
    const wchar_t* tel_key = tel_get_key();
    char* body = NULL;
    DWORD body_len = 0, lines = 0;
    char now_t[40] = { 0 };
    struct jyb_http_resp resp;
    DWORD err = 0;
    char sidw8[64] = { 0 };
    wchar_t sidw[64] = { 0 };
    bool ok = false;

    if (ctx == NULL) return false;
    if (tel_get_mode() == JYB_TEL_MODE_OFF) return false;
    if (tel_url == NULL || tel_url[0] == L'\0' || tel_key == NULL || tel_key[0] == L'\0') return false;

    if (!diag_build_body(ctx, &body, &body_len, &lines, now_t, sizeof(now_t))) {
        tel_event(TEL_LVL_WARN, "diag.fail", "", "build bundle failed", 0, 0, 0);
        return false;
    }
    body_len = (DWORD)strlen(body);

    StringCchCopyW(base, sizeof(base) / sizeof(base[0]), tel_url);
    {
        size_t len = wcslen(base);
        while (len > 0 && (base[len - 1] == L'/' || base[len - 1] == L'\\')) base[--len] = L'\0';
        if (len >= 7 && _wcsicmp(base + len - 7, L"/ingest") == 0) base[len - 7] = L'\0';
    }
    StringCchPrintfW(url, sizeof(url) / sizeof(url[0]), L"%s/diag", base);
    sidw8[0] = '\0';
    if (tel_get_sid() != NULL) StringCchCopyA(sidw8, sizeof(sidw8), tel_get_sid());
    MultiByteToWideChar(CP_UTF8, 0, sidw8, -1, sidw, (int)(sizeof(sidw) / sizeof(sidw[0])));
    StringCchPrintfW(headers, sizeof(headers) / sizeof(headers[0]),
                     L"Content-Type: application/x-ndjson\r\nX-JYB-Key: %s\r\nX-JYB-Sid: %s\r\n",
                     tel_key, sidw);

    ZeroMemory(&resp, sizeof(resp));
    if (!jyb_http_post(url, headers, body, body_len, 20000, 4096, &resp, &err)) {
        char msg[64];
        StringCchPrintfA(msg, sizeof(msg), "post failed err=%lu", (unsigned long)err);
        tel_event(TEL_LVL_WARN, "diag.fail", "", msg, (long)body_len, 0, 0);
        notify_set_diag_text(L"诊断包上传失败（网络错误）");
        HeapFree(GetProcessHeap(), 0, body);
        return false;
    }
    ok = (resp.status >= 200 && resp.status < 300);
    if (ok) {
        /* 只有 2xx 才推进 checkpoint */
        wchar_t noww[64] = { 0 };
        diag_paths(root, state);
        MultiByteToWideChar(CP_UTF8, 0, now_t, -1, noww, (int)(sizeof(noww) / sizeof(noww[0])));
        WritePrivateProfileStringW(L"diag", L"last_t", noww, state);
        char msg[64];
        StringCchPrintfA(msg, sizeof(msg), "uploaded ok lines=%lu", (unsigned long)lines);
        tel_event(TEL_LVL_INFO, "diag.upload", "", msg, (long)body_len, (long)lines, (long)resp.status);
        wchar_t text[160];
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                         L"已上传诊断包 %lu KB（%lu 行）", (unsigned long)((body_len + 1023) / 1024), (unsigned long)lines);
        notify_set_diag_text(text);
    }
    else {
        char msg[64];
        StringCchPrintfA(msg, sizeof(msg), "http %lu", (unsigned long)resp.status);
        tel_event(TEL_LVL_WARN, "diag.fail", "", msg, (long)body_len, (long)lines, (long)resp.status);
        wchar_t text[128];
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                         L"诊断包上传失败（HTTP %lu）", (unsigned long)resp.status);
        notify_set_diag_text(text);
    }
    if (manual) {
        wchar_t text[128];
        StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                         ok ? L"手动上传诊断包完成" : L"手动上传诊断包失败");
        notify_balloon_async(ctx, L"JiYuBlind - 诊断包", text,
                             ok ? NIIF_INFO : NIIF_WARNING);
    }
    jyb_http_resp_free(&resp);
    HeapFree(GetProcessHeap(), 0, body);
    return ok;
}

static DWORD WINAPI diag_worker_proc(LPVOID param) {
    struct context* ctx = (struct context*)param;
    DWORD last_interval = -1;
    DWORD next_due = 0;
    for (;;) {
        if (InterlockedCompareExchange(&g_diag_stop, 0, 0) != 0) break;
        bool manual = InterlockedExchange(&g_diag_force, 0) != 0;
        int interval = diag_get_interval(ctx);
        DWORD now = GetTickCount();
        if (manual) {
            diag_upload_now(ctx, true);
            if (interval > 0) {
                last_interval = (DWORD)interval;
                next_due = now + (DWORD)interval * 60000u + (GetTickCount() % 60000u);
            }
        }
        else if (interval <= 0) {
            last_interval = 0;
        }
        else {
            if (last_interval != (DWORD)interval) {
                last_interval = (DWORD)interval;
                next_due = now + (DWORD)interval * 60000u + (GetTickCount() % 60000u);
            }
            if ((long)(now - next_due) >= 0) {
                bool ok = diag_upload_now(ctx, false);
                if (ok) {
                    next_due = now + (DWORD)interval * 60000u + (GetTickCount() % 60000u);
                }
                else {
                    next_due = now + 600000u;   /* 失败 10 分钟后再试 */
                }
            }
        }
        WaitForSingleObject(g_diag_wake, 1000);
    }
    return 0;
}

void diag_init(struct context* ctx) {
    if (ctx == NULL || g_diag_thread != NULL) return;
    g_diag_ctx = ctx;
    InterlockedExchange(&g_diag_stop, 0);
    InterlockedExchange(&g_diag_force, 0);
    if (g_diag_wake == NULL) g_diag_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_diag_wake != NULL) {
        g_diag_thread = CreateThread(NULL, 0, diag_worker_proc, ctx, 0, NULL);
    }
}

void diag_shutdown(struct context* ctx) {
    (void)ctx;
    InterlockedExchange(&g_diag_stop, 1);
    if (g_diag_wake != NULL) SetEvent(g_diag_wake);
    if (g_diag_thread != NULL) {
        WaitForSingleObject(g_diag_thread, 25000);
        CloseHandle(g_diag_thread);
        g_diag_thread = NULL;
    }
    if (g_diag_wake != NULL) { CloseHandle(g_diag_wake); g_diag_wake = NULL; }
    g_diag_ctx = NULL;
}

void diag_trigger_now(struct context* ctx) {
    (void)ctx;
    InterlockedExchange(&g_diag_force, 1);
    if (g_diag_wake != NULL) SetEvent(g_diag_wake);
}

void diag_reschedule(struct context* ctx) {
    (void)ctx;
    if (g_diag_wake != NULL) SetEvent(g_diag_wake);
}
