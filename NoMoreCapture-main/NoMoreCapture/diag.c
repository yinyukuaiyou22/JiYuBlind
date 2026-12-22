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
/* Log rotation triggers at 4 MiB before a write, so a rotated file can exceed
   4 MiB by one complete line; allow that overshoot when reading a log file. */
#define DIAG_MAX_COLLECT (4 * 1024 * 1024)
#define DIAG_MAX_INPUT (DIAG_MAX_COLLECT + 64 * 1024)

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
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > DIAG_MAX_INPUT) {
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

/* Append a complete sanitized line.  The collected buffer is capped at
   DIAG_MAX_COLLECT; when full, drop the oldest whole lines down to half so
   the newest records (and the newest log file) are never discarded. */
static bool append_buf(char** buf, DWORD* len, DWORD* cap, const char* data, DWORD n) {
    if (n == 0) return true;
    if (n > DIAG_MAX_COLLECT) return false;
    if (*len + n > DIAG_MAX_COLLECT) {
        DWORD keep = DIAG_MAX_COLLECT / 2;
        DWORD drop = 0;
        if (*buf != NULL && *len > keep) {
            drop = *len - keep;
            while (drop < *len && (*buf)[drop] != '\n') drop++;
            if (drop < *len) drop++;
            if (drop > 0) {
                memmove(*buf, *buf + drop, *len - drop);
                *len -= drop;
            }
        }
    }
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

/* ------------------------------------------------------------------------
 * 诊断上传字段白名单与最小 JSON 解析器
 *
 * 服务端 /diag（server.js sanitizeEvent）只接受允许字段；客户端在上传前
 * 再按白名单重建 NDJSON，默认排除自由文本 msg、原始路径、窗口标题、账号、
 * 令牌和未知字段。任何解析失败的行直接丢弃，绝不回退发送原始行。
 * 允许字段：
 *   t(40) sid(64) ver(32) os(32) arch(8) comp(4) ev(40) img(80)
 *   lvl pid a b c code addr (整数)
 * 其中 msg 永不发送；img 仅允许无路径分隔符的 ASCII 程序名。
 * ---------------------------------------------------------------------- */

#define DIAG_IN_LINE_MAX   8192
#define DIAG_OUT_LINE_MAX  1024

static void json_skip_ws(const char** pp, const char* end) {
    const char* p = *pp;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    *pp = p;
}

static int json_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool json_hex4(const char** pp, const char* end, unsigned* out) {
    const char* p = *pp;
    unsigned v = 0;
    if (end - p < 4) return false;
    for (int i = 0; i < 4; i++) {
        int d = json_hex_digit(p[i]);
        if (d < 0) return false;
        v = (v << 4) | (unsigned)d;
    }
    *pp = p + 4;
    *out = v;
    return true;
}

static void json_put_cp(char* out, size_t cap, size_t* n, unsigned cp) {
    unsigned char b[4];
    size_t k;
    if (cp < 0x80) { b[0] = (unsigned char)cp; k = 1; }
    else if (cp < 0x800) {
        b[0] = (unsigned char)(0xC0 | (cp >> 6));
        b[1] = (unsigned char)(0x80 | (cp & 0x3F));
        k = 2;
    }
    else if (cp < 0x10000) {
        b[0] = (unsigned char)(0xE0 | (cp >> 12));
        b[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (cp & 0x3F));
        k = 3;
    }
    else {
        b[0] = (unsigned char)(0xF0 | (cp >> 18));
        b[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (unsigned char)(0x80 | (cp & 0x3F));
        k = 4;
    }
    for (size_t i = 0; i < k; i++) {
        if (out != NULL && *n + 1 < cap) out[*n] = (char)b[i];
        (*n)++;
    }
}

/* Parse one JSON string; out may be NULL when the caller only needs validation.
   *out_len receives the decoded byte length even when truncated by cap. */
static bool json_parse_string(const char** pp, const char* end,
                              char* out, size_t cap, size_t* out_len) {
    const char* p = *pp;
    size_t n = 0;
    if (p >= end || *p != '"') return false;
    p++;
    while (p < end) {
        unsigned char c = (unsigned char)*p++;
        if (c == '"') {
            if (out != NULL && cap > 0) out[n < cap ? n : cap - 1] = '\0';
            if (out_len != NULL) *out_len = n;
            *pp = p;
            return true;
        }
        if (c < 0x20) return false;
        if (c != '\\') {
            if (out != NULL && n + 1 < cap) out[n] = (char)c;
            n++;
            continue;
        }
        if (p >= end) return false;
        char esc = *p++;
        unsigned cp;
        switch (esc) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = '\b'; break;
        case 'f': cp = '\f'; break;
        case 'n': cp = '\n'; break;
        case 'r': cp = '\r'; break;
        case 't': cp = '\t'; break;
        case 'u': {
            unsigned u;
            if (!json_hex4(&p, end, &u)) return false;
            if (u >= 0xD800 && u <= 0xDBFF) {
                unsigned lo;
                if (p + 1 < end && p[0] == '\\' && p[1] == 'u') {
                    const char* q = p + 2;
                    if (!json_hex4(&q, end, &lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                    p = q;
                    cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                }
                else {
                    return false;
                }
            }
            else if (u >= 0xDC00 && u <= 0xDFFF) {
                return false;
            }
            else {
                cp = u;
            }
            break;
        }
        default:
            return false;
        }
        json_put_cp(out, cap, &n, cp);
    }
    return false;
}

static bool json_parse_number(const char** pp, const char* end, bool* is_int, long long* out) {
    const char* start = *pp;
    const char* p = start;
    bool neg = false;
    bool frac = false;
    if (p < end && *p == '-') { neg = true; p++; }
    if (p >= end) return false;
    if (*p == '0') {
        p++;
        if (p < end && *p >= '0' && *p <= '9') return false;
    }
    else if (*p >= '1' && *p <= '9') {
        while (p < end && *p >= '0' && *p <= '9') p++;
    }
    else {
        return false;
    }
    const char* int_end = p;
    if (p < end && *p == '.') {
        frac = true;
        p++;
        if (p >= end || *p < '0' || *p > '9') return false;
        while (p < end && *p >= '0' && *p <= '9') p++;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        frac = true;
        p++;
        if (p < end && (*p == '+' || *p == '-')) p++;
        if (p >= end || *p < '0' || *p > '9') return false;
        while (p < end && *p >= '0' && *p <= '9') p++;
    }
    if (is_int) *is_int = !frac;
    if (out != NULL && !frac) {
        const char* q = start + (neg ? 1 : 0);
        unsigned long long v = 0;
        bool overflow = false;
        for (; q < int_end; q++) {
            unsigned d = (unsigned)(*q - '0');
            if (v > (0x7FFFFFFFFFFFFFFFULL - d) / 10ULL) { overflow = true; break; }
            v = v * 10ULL + d;
        }
        if (overflow) {
            if (is_int) *is_int = false;
        }
        else if (neg) {
            *out = (long long)(-(long long)v);
        }
        else {
            *out = (long long)v;
        }
    }
    *pp = p;
    return true;
}

static bool json_skip_value(const char** pp, const char* end, int depth);

static bool json_skip_container(const char** pp, const char* end, int depth, char open, char close) {
    const char* p = *pp;
    p++;
    json_skip_ws(&p, end);
    if (p < end && *p == close) { p++; *pp = p; return true; }
    for (;;) {
        json_skip_ws(&p, end);
        if (open == '{') {
            size_t klen = 0;
            if (!json_parse_string(&p, end, NULL, 0, &klen) || klen == 0) return false;
            json_skip_ws(&p, end);
            if (p >= end || *p != ':') return false;
            p++;
        }
        if (!json_skip_value(&p, end, depth + 1)) return false;
        json_skip_ws(&p, end);
        if (p >= end) return false;
        if (*p == ',') { p++; continue; }
        if (*p == close) { p++; *pp = p; return true; }
        return false;
    }
}

static bool json_skip_value(const char** pp, const char* end, int depth) {
    const char* p = *pp;
    json_skip_ws(&p, end);
    if (p >= end) return false;
    if (depth > 8) return false;
    if (*p == '"') {
        size_t len = 0;
        const char* q = p;
        if (!json_parse_string(&q, end, NULL, 0, &len)) return false;
        *pp = q;
        return true;
    }
    if (*p == '{') return json_skip_container(pp, end, depth, '{', '}');
    if (*p == '[') return json_skip_container(pp, end, depth, '[', ']');
    if (end - p >= 4 && memcmp(p, "true", 4) == 0) { *pp = p + 4; return true; }
    if (end - p >= 5 && memcmp(p, "false", 5) == 0) { *pp = p + 5; return true; }
    if (end - p >= 4 && memcmp(p, "null", 4) == 0) { *pp = p + 4; return true; }
    {
        bool is_int = false;
        const char* q = p;
        if (!json_parse_number(&q, end, &is_int, NULL)) return false;
        *pp = q;
        return true;
    }
}

static bool diag_str_ascii(const char* s, size_t n, size_t max, bool allow_dot_dash) {
    if (s == NULL || n == 0 || n > max) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E) return false;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') continue;
        if (allow_dot_dash && (c == '.' || c == '-')) continue;
        return false;
    }
    return true;
}

static bool diag_valid_t(const char* s, size_t n) {
    if (s == NULL || n == 0 || n > 40) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') || c == ':' || c == '.' ||
            c == '-' || c == '+' || c == '_') continue;
        return false;
    }
    return true;
}

static bool diag_valid_ev(const char* s, size_t n) {
    if (s == NULL || n == 0 || n > 40) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-') continue;
        return false;
    }
    return true;
}

static bool diag_valid_img(const char* s, size_t n) {
    if (s == NULL || n == 0 || n > 80) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E) return false;
        if (c == '"' || c == '\\' || c == '/' || c == ':' || c == ' ') return false;
    }
    return true;
}

struct diag_ev {
    char t[41], sid[65], ver[33], os[33], arch[9], comp[5], ev[41], img[81];
    bool has_t, has_sid, has_ver, has_os, has_arch, has_comp, has_ev, has_img;
    bool has_lvl, has_pid, has_a, has_b, has_c, has_code, has_addr;
    long long lvl, pid, a, b, c, code, addr;
};

static void diag_ev_clear(struct diag_ev* e) {
    ZeroMemory(e, sizeof(*e));
}

static bool diag_field_eq(const char* key, size_t klen, const char* name) {
    size_t n = strlen(name);
    return klen == n && memcmp(key, name, n) == 0;
}

/* Parse one log line, keep only allowlisted fields and rebuild a compact JSON
   line.  Returns false for malformed lines or lines without a usable event
   name/timestamp; callers must drop such lines (never upload the raw text). */
static bool diag_sanitize_line(const char* line, DWORD len, char* out, size_t out_cap,
                               char* ts_out, DWORD ts_cap) {
    struct diag_ev e;
    const char* p = line;
    const char* end = line + len;
    char key[32];
    diag_ev_clear(&e);

    json_skip_ws(&p, end);
    if (p >= end || *p != '{') return false;
    p++;
    json_skip_ws(&p, end);
    if (p < end && *p == '}') {
        p++;
    }
    else {
        for (;;) {
            size_t klen = 0;
            json_skip_ws(&p, end);
            if (!json_parse_string(&p, end, key, sizeof(key), &klen)) return false;
            json_skip_ws(&p, end);
            if (p >= end || *p != ':') return false;
            p++;
            json_skip_ws(&p, end);
            if (p >= end) return false;

            if (klen < sizeof(key) && *p == '"' &&
                (diag_field_eq(key, klen, "t") || diag_field_eq(key, klen, "sid") ||
                 diag_field_eq(key, klen, "ver") || diag_field_eq(key, klen, "os") ||
                 diag_field_eq(key, klen, "arch") || diag_field_eq(key, klen, "comp") ||
                 diag_field_eq(key, klen, "ev") || diag_field_eq(key, klen, "img"))) {
                char val[128];
                size_t vlen = 0;
                if (!json_parse_string(&p, end, val, sizeof(val), &vlen)) return false;
                if (diag_field_eq(key, klen, "t") && diag_valid_t(val, vlen)) {
                    if (vlen >= sizeof(e.t)) return false;
                    memcpy(e.t, val, vlen + 1); e.has_t = true;
                }
                else if (diag_field_eq(key, klen, "sid") && vlen <= 64 && diag_str_ascii(val, vlen, 64, true)) {
                    memcpy(e.sid, val, vlen + 1); e.has_sid = true;
                }
                else if (diag_field_eq(key, klen, "ver") && vlen <= 32 && diag_str_ascii(val, vlen, 32, true)) {
                    memcpy(e.ver, val, vlen + 1); e.has_ver = true;
                }
                else if (diag_field_eq(key, klen, "os") && vlen <= 32 && diag_str_ascii(val, vlen, 32, true)) {
                    memcpy(e.os, val, vlen + 1); e.has_os = true;
                }
                else if (diag_field_eq(key, klen, "arch") && vlen <= 8 && diag_str_ascii(val, vlen, 8, false)) {
                    memcpy(e.arch, val, vlen + 1); e.has_arch = true;
                }
                else if (diag_field_eq(key, klen, "comp") && vlen <= 4 && diag_str_ascii(val, vlen, 4, false)) {
                    memcpy(e.comp, val, vlen + 1); e.has_comp = true;
                }
                else if (diag_field_eq(key, klen, "ev") && diag_valid_ev(val, vlen)) {
                    memcpy(e.ev, val, vlen + 1); e.has_ev = true;
                }
                else if (diag_field_eq(key, klen, "img") && diag_valid_img(val, vlen)) {
                    memcpy(e.img, val, vlen + 1); e.has_img = true;
                }
                /* Invalid/overlong optional values are omitted; a bad ev fails below. */
            }
            else if (klen < sizeof(key) && (*p == '-' || (*p >= '0' && *p <= '9')) &&
                     (diag_field_eq(key, klen, "lvl") || diag_field_eq(key, klen, "pid") ||
                      diag_field_eq(key, klen, "a") || diag_field_eq(key, klen, "b") ||
                      diag_field_eq(key, klen, "c") || diag_field_eq(key, klen, "code") ||
                      diag_field_eq(key, klen, "addr"))) {
                const char* q = p;
                bool is_int = false;
                long long num = 0;
                if (!json_parse_number(&q, end, &is_int, &num)) return false;
                p = q;
                if (is_int) {
                    if (diag_field_eq(key, klen, "lvl")) { e.lvl = num; e.has_lvl = true; }
                    else if (diag_field_eq(key, klen, "pid")) { e.pid = num; e.has_pid = true; }
                    else if (diag_field_eq(key, klen, "a")) { e.a = num; e.has_a = true; }
                    else if (diag_field_eq(key, klen, "b")) { e.b = num; e.has_b = true; }
                    else if (diag_field_eq(key, klen, "c")) { e.c = num; e.has_c = true; }
                    else if (diag_field_eq(key, klen, "code")) { e.code = num; e.has_code = true; }
                    else if (diag_field_eq(key, klen, "addr")) { e.addr = num; e.has_addr = true; }
                }
            }
            else {
                /* msg and every unknown/nested field: validate and discard. */
                if (!json_skip_value(&p, end, 0)) return false;
            }

            json_skip_ws(&p, end);
            if (p >= end) return false;
            if (*p == ',') { p++; continue; }
            if (*p == '}') { p++; break; }
            return false;
        }
    }
    json_skip_ws(&p, end);
    if (p != end) return false;

    if (!e.has_t || !diag_valid_t(e.t, strlen(e.t))) return false;
    if (!e.has_ev || !diag_valid_ev(e.ev, strlen(e.ev))) return false;

    if (!e.has_sid) {
        const char* sid = tel_get_sid();
        if (sid != NULL && strlen(sid) <= 64 && diag_str_ascii(sid, strlen(sid), 64, true)) {
            memcpy(e.sid, sid, strlen(sid) + 1);
            e.has_sid = true;
        }
    }
    if (!e.has_sid) return false;
    if (!e.has_ver) { StringCchCopyA(e.ver, sizeof(e.ver), JYB_VERSION_STR); e.has_ver = true; }
    if (!e.has_os) {
        const char* os = tel_get_osver();
        if (os != NULL && strlen(os) <= 32 && diag_str_ascii(os, strlen(os), 32, true)) {
            StringCchCopyA(e.os, sizeof(e.os), os);
        }
        else {
            StringCchCopyA(e.os, sizeof(e.os), "unknown");
        }
        e.has_os = true;
    }
    if (!e.has_arch) {
        StringCchCopyA(e.arch, sizeof(e.arch), sizeof(void*) == 8 ? "x64" : "x86");
        e.has_arch = true;
    }
    if (!e.has_comp) { StringCchCopyA(e.comp, sizeof(e.comp), "H"); e.has_comp = true; }

    if (ts_out != NULL && ts_cap > 0) {
        StringCchCopyA(ts_out, ts_cap, e.t);
    }

    size_t pos = 0;
    bool first = true;
#define DIAG_APPEND(...) do { \
        if (pos >= out_cap) return false; \
        int _n = snprintf(out + pos, out_cap - pos, __VA_ARGS__); \
        if (_n < 0 || (size_t)_n >= out_cap - pos) return false; \
        pos += (size_t)_n; \
    } while (0)
#define DIAG_APP_START(k, v) do { \
        DIAG_APPEND("%s\"%s\":\"%s\"", first ? "" : ",", (k), (v)); \
        first = false; \
    } while (0)
#define DIAG_APP_INT(k, v) do { \
        DIAG_APPEND("%s\"%s\":%lld", first ? "" : ",", (k), (v)); \
        first = false; \
    } while (0)

    /* Fixed metadata prefix (all validated). */
    out[0] = '\0';
    DIAG_APPEND("{\"t\":\"%s\",\"sid\":\"%s\",\"ver\":\"%s\",\"os\":\"%s\","
                "\"arch\":\"%s\",\"comp\":\"%s\",\"ev\":\"%s\"",
                e.t, e.sid, e.ver, e.os, e.arch, e.comp, e.ev);
    first = false;
    if (e.has_lvl) DIAG_APP_INT("lvl", e.lvl);
    if (e.has_pid) DIAG_APP_INT("pid", e.pid);
    if (e.has_img) DIAG_APP_START("img", e.img);
    if (e.has_a) DIAG_APP_INT("a", e.a);
    if (e.has_b) DIAG_APP_INT("b", e.b);
    if (e.has_c) DIAG_APP_INT("c", e.c);
    if (e.has_code) DIAG_APP_INT("code", e.code);
    if (e.has_addr) DIAG_APP_INT("addr", e.addr);
    DIAG_APPEND("}");
#undef DIAG_APP_INT
#undef DIAG_APP_START
#undef DIAG_APPEND
    return true;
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
            if (line_len > 0 && line_len < DIAG_IN_LINE_MAX) {
                char clean[DIAG_OUT_LINE_MAX];
                char ts[40] = { 0 };
                if (diag_sanitize_line(data + pos, line_len, clean, sizeof(clean), ts, sizeof(ts))) {
                    if (last_t[0] == '\0' || strcmp(ts, last_t) > 0) {
                        DWORD clean_len = (DWORD)strlen(clean);
                        if (clean_len + 1 <= sizeof(clean)) {
                            clean[clean_len++] = '\n';
                            append_buf(&collected, &col_len, &col_cap, clean, clean_len);
                        }
                    }
                }
            }
            pos = end + 1;
        }
        HeapFree(GetProcessHeap(), 0, data);
    }

    diag_iso_now(now_t, sizeof(now_t));
    if (out_t != NULL && t_cap > 0) {
        StringCchCopyA(out_t, t_cap, now_t);
    }

    ZeroMemory(&st, sizeof(st));
    guard_get_status(ctx, &st);
    {
        /* Snapshot carries only allowlisted fields too; msg is never uploaded. */
        StringCchPrintfA(snapshot, sizeof(snapshot),
            "{\"t\":\"%s\",\"sid\":\"%s\",\"ver\":\"" JYB_VERSION_STR "\","
            "\"os\":\"%s\",\"arch\":\"%s\",\"comp\":\"H\",\"ev\":\"diag.snapshot\",\"lvl\":1,"
            "\"pid\":%lu,\"a\":%d,\"b\":%d,\"c\":%d}\n",
            now_t, tel_get_sid() ? tel_get_sid() : "",
            tel_get_osver() ? tel_get_osver() : "?", (sizeof(void*) == 8 ? "x64" : "x86"),
            (unsigned long)GetCurrentProcessId(),
            ctx && ctx->guard.armed ? 1 : 0,
            ctx ? ctx->prevent_sleep : 0,
            ctx ? ctx->diag_interval_min : 0);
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
    /* Count only complete lines actually present in the uploaded body. */
    DWORD tail_lines = 0;
    for (DWORD i = 0; i < tail_len; i++) {
        if (tail[i] == '\n') tail_lines++;
    }
    if (collected) HeapFree(GetProcessHeap(), 0, collected);
    *out_body = body;
    *out_len = body_len;
    *out_lines = tail_lines + 1;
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

static void diag_manual_finish(struct context* ctx, bool ok, const wchar_t* text) {
    if (text != NULL && text[0] != L'\0') notify_set_diag_text(text);
    if (ctx == NULL) return;
    wchar_t msg[128];
    StringCchPrintfW(msg, sizeof(msg) / sizeof(msg[0]),
                     ok ? L"手动上传诊断包完成" : L"手动上传诊断包失败");
    notify_balloon_async(ctx, L"JiYuBlind - 诊断包", msg,
                         ok ? NIIF_INFO : NIIF_WARNING);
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
    if (tel_get_mode() == JYB_TEL_MODE_OFF) {
        if (manual) diag_manual_finish(ctx, false, L"诊断包上传失败（远端上报已关闭）");
        return false;
    }
    if (tel_url == NULL || tel_url[0] == L'\0' || tel_key == NULL || tel_key[0] == L'\0') {
        if (manual) diag_manual_finish(ctx, false, L"诊断包上传失败（未配置诊断地址或密钥）");
        return false;
    }

    if (!diag_build_body(ctx, &body, &body_len, &lines, now_t, sizeof(now_t))) {
        tel_event(TEL_LVL_WARN, "diag.fail", "", "build bundle failed", 0, 0, 0);
        if (manual) diag_manual_finish(ctx, false, L"诊断包上传失败（无法生成诊断包）");
        else notify_set_diag_text(L"诊断包上传失败（无法生成诊断包）");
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
        if (manual) diag_manual_finish(ctx, false, L"诊断包上传失败（网络错误）");
        else notify_set_diag_text(L"诊断包上传失败（网络错误）");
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
