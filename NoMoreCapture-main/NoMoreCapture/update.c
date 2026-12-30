// update.c —— 签名清单 + 后台下载 + 下次启动替换
//
// 清单与 exe 都来自服务端，但客户端只信任内嵌 ECDSA P-256 公钥验证过的清单，
// 再用清单里的 SHA-256/大小校验 exe；服务端不持有签名私钥。
// 下载只在后台进行，不打断当前进程；下次启动进入 --apply-update 助手模式完成替换。
#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"
#include "update.h"
#include "update_keys.h"
#include "net_http.h"
#include "notify.h"
#include "telemetry.h"
#include <bcrypt.h>
#include <strsafe.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")

#define UPDATE_MAX_MANIFEST (16 * 1024)
#define UPDATE_MAX_EXE      (8 * 1024 * 1024)

static HANDLE g_update_stop = NULL;
static HANDLE g_update_trigger = NULL;
static HANDLE g_update_thread = NULL;
static struct context* g_update_ctx = NULL;
static int g_server_interval_min = 0;
static wchar_t g_startup_balloon[320];
static DWORD g_startup_balloon_flags = NIIF_INFO;
static bool g_startup_applied = false;

/* ---------------- 基础工具 ---------------- */

static void wide_to_utf8(const wchar_t* src, char* dst, int cap) {
    if (dst == NULL || cap <= 0) return;
    dst[0] = '\0';
    if (src == NULL) return;
    WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL);
    dst[cap - 1] = '\0';
}

static void utf8_to_wide(const char* src, wchar_t* dst, int cap) {
    if (dst == NULL || cap <= 0) return;
    dst[0] = L'\0';
    if (src == NULL) return;
    MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap);
    dst[cap - 1] = L'\0';
}

static bool ensure_dir(const wchar_t* path) {
    if (CreateDirectoryW(path, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool update_paths(wchar_t* base, wchar_t* updates) {
    wchar_t root[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    StringCchPrintfW(base, MAX_PATH, L"%s\\JiYuBlind", root);
    if (!ensure_dir(base)) return false;
    StringCchPrintfW(updates, MAX_PATH, L"%s\\updates", base);
    if (!ensure_dir(updates)) return false;
    return true;
}

static bool read_file_all(const wchar_t* path, DWORD max_bytes, char** out_buf, DWORD* out_len) {
    HANDLE h;
    LARGE_INTEGER sz;
    DWORD got = 0;
    char* buf;
    if (out_buf == NULL || out_len == NULL) return false;
    *out_buf = NULL;
    *out_len = 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (LONGLONG)max_bytes) {
        CloseHandle(h);
        return false;
    }
    buf = (char*)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sz.QuadPart);
    if (buf == NULL) { CloseHandle(h); return false; }
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart) {
        HeapFree(GetProcessHeap(), 0, buf);
        CloseHandle(h);
        return false;
    }
    CloseHandle(h);
    *out_buf = buf;
    *out_len = got;
    return true;
}

static bool write_file_atomic(const wchar_t* path, const void* data, DWORD len) {
    wchar_t tmp[MAX_PATH + 8];
    HANDLE h;
    DWORD written = 0;
    StringCchPrintfW(tmp, MAX_PATH + 8, L"%s.part", path);
    DeleteFileW(tmp);
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (!WriteFile(h, data, len, &written, NULL) || written != len) {
        CloseHandle(h);
        DeleteFileW(tmp);
        return false;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return false;
    }
    return true;
}

static bool sha256_bytes(const void* data, DWORD len, unsigned char digest[32]) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    DWORD obj_len = 0, cb = 0, res = 0;
    UCHAR* obj = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return false;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb, 0) != 0) goto done;
    obj = (UCHAR*)HeapAlloc(GetProcessHeap(), 0, obj_len);
    if (obj == NULL) goto done;
    if (BCryptCreateHash(alg, &hash, obj, obj_len, NULL, 0, 0) != 0) goto done;
    if (BCryptHashData(hash, (PUCHAR)data, len, 0) != 0) goto done;
    if (BCryptFinishHash(hash, digest, 32, 0) != 0) goto done;
    ok = true;
done:
    if (hash != NULL) BCryptDestroyHash(hash);
    if (obj != NULL) HeapFree(GetProcessHeap(), 0, obj);
    if (alg != NULL) BCryptCloseAlgorithmProvider(alg, 0);
    (void)res;
    return ok;
}

static void hex_encode(const unsigned char* data, DWORD len, char* out) {
    static const char hex[] = "0123456789abcdef";
    for (DWORD i = 0; i < len; i++) {
        out[i * 2] = hex[data[i] >> 4];
        out[i * 2 + 1] = hex[data[i] & 0xF];
    }
    out[len * 2] = '\0';
}

static bool sha256_hex(const void* data, DWORD len, char out_hex[65]) {
    unsigned char digest[32];
    if (!sha256_bytes(data, len, digest)) return false;
    hex_encode(digest, 32, out_hex);
    return true;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool hex_decode(const char* hex, unsigned char* out, int out_len) {
    if (hex == NULL || (int)strlen(hex) != out_len * 2) return false;
    for (int i = 0; i < out_len; i++) {
        int hi = hex_val(hex[i * 2]);
        int lo = hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return true;
}

static int base64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int base64_decode(const char* in, unsigned char* out, int out_cap) {
    int o = 0;
    int vals[4];
    int n = 0;
    if (in == NULL) return -1;
    for (const char* p = in; *p; p++) {
        char c = *p;
        if (c == '=' || c == '\r' || c == '\n' || c == ' ') {
            if (c == '=') break;
            continue;
        }
        int v = base64_val(c);
        if (v < 0) return -1;
        vals[n++] = v;
        if (n == 4) {
            int v0 = vals[0], v1 = vals[1], v2 = vals[2], v3 = vals[3];
            if (o + 3 > out_cap) return -1;
            out[o++] = (unsigned char)((v0 << 2) | (v1 >> 4));
            out[o++] = (unsigned char)(((v1 & 0xF) << 4) | (v2 >> 2));
            out[o++] = (unsigned char)(((v2 & 0x3) << 6) | v3);
            n = 0;
        }
    }
    if (n == 2) {
        if (o + 1 > out_cap) return -1;
        out[o++] = (unsigned char)((vals[0] << 2) | (vals[1] >> 4));
    }
    else if (n == 3) {
        if (o + 2 > out_cap) return -1;
        out[o++] = (unsigned char)((vals[0] << 2) | (vals[1] >> 4));
        out[o++] = (unsigned char)(((vals[1] & 0xF) << 4) | (vals[2] >> 2));
    }
    else if (n == 1) {
        return -1;
    }
    return o;
}

static bool verify_manifest_signature(const void* body, DWORD body_len, const char* sig_b64) {
    unsigned char sig[96];
    int sig_len;
    unsigned char pub_x[32], pub_y[32];
    struct {
        BCRYPT_ECCKEY_BLOB hdr;
        UCHAR x[32];
        UCHAR y[32];
    } blob;
    BCRYPT_ALG_HANDLE ecdsa_alg = NULL;
    BCRYPT_ALG_HANDLE sha_alg = NULL;
    BCRYPT_KEY_HANDLE key = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char digest[32];
    DWORD obj_len = 0, cb = 0;
    UCHAR* obj = NULL;
    bool ok = false;

    if (sig_b64 == NULL || sig_b64[0] == '\0') return false;
    sig_len = base64_decode(sig_b64, sig, (int)sizeof(sig));
    if (sig_len != 64) return false;   /* ECDSA P-256 r||s */
    if (!hex_decode(JYB_UPDATE_PUBKEY_X, pub_x, 32) ||
        !hex_decode(JYB_UPDATE_PUBKEY_Y, pub_y, 32)) {
        return false;
    }
    ZeroMemory(&blob, sizeof(blob));
    blob.hdr.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    blob.hdr.cbKey = 32;
    memcpy(blob.x, pub_x, 32);
    memcpy(blob.y, pub_y, 32);

    if (BCryptOpenAlgorithmProvider(&ecdsa_alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) != 0) goto done;
    if (BCryptImportKeyPair(ecdsa_alg, NULL, BCRYPT_ECCPUBLIC_BLOB, &key,
                            (PUCHAR)&blob, (ULONG)sizeof(blob), 0) != 0) goto done;
    if (BCryptOpenAlgorithmProvider(&sha_alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) goto done;
    if (BCryptGetProperty(sha_alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb, 0) != 0) goto done;
    obj = (UCHAR*)HeapAlloc(GetProcessHeap(), 0, obj_len);
    if (obj == NULL) goto done;
    if (BCryptCreateHash(sha_alg, &hash, obj, obj_len, NULL, 0, 0) != 0) goto done;
    if (BCryptHashData(hash, (PUCHAR)body, body_len, 0) != 0) goto done;
    if (BCryptFinishHash(hash, digest, 32, 0) != 0) goto done;
    ok = (BCryptVerifySignature(key, NULL, digest, 32,
                                sig, (ULONG)sig_len, 0) == 0);
done:
    if (hash != NULL) BCryptDestroyHash(hash);
    if (obj != NULL) HeapFree(GetProcessHeap(), 0, obj);
    if (key != NULL) BCryptDestroyKey(key);
    if (sha_alg != NULL) BCryptCloseAlgorithmProvider(sha_alg, 0);
    if (ecdsa_alg != NULL) BCryptCloseAlgorithmProvider(ecdsa_alg, 0);
    return ok;
}

/* ---------------- 极简 JSON 取值（只读、有边界） ---------------- */

static const char* json_find_value(const char* body, const char* key) {
    char pat[80];
    const char* p;
    if (body == NULL || key == NULL) return NULL;
    StringCchPrintfA(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(body, pat);
    if (p == NULL) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static bool json_get_string(const char* body, const char* key, char* out, int cap) {
    const char* p = json_find_value(body, key);
    int o = 0;
    if (out == NULL || cap <= 0) return false;
    out[0] = '\0';
    if (p == NULL || *p != '"') return false;
    p++;
    while (*p && *p != '"') {
        unsigned int cp = 0;
        if (*p == '\\') {
            p++;
            switch (*p) {
            case '"': cp = '"'; p++; break;
            case '\\': cp = '\\'; p++; break;
            case '/': cp = '/'; p++; break;
            case 'b': cp = '\b'; p++; break;
            case 'f': cp = '\f'; p++; break;
            case 'n': cp = '\n'; p++; break;
            case 'r': cp = '\r'; p++; break;
            case 't': cp = '\t'; p++; break;
            case 'u': {
                unsigned int v = 0;
                p++;
                for (int i = 0; i < 4; i++) {
                    int h = hex_val(*p);
                    if (h < 0) return false;
                    v = (v << 4) | (unsigned)h;
                    p++;
                }
                cp = v;
                if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                    unsigned int lo = 0;
                    p += 2;
                    for (int i = 0; i < 4; i++) {
                        int h = hex_val(*p);
                        if (h < 0) return false;
                        lo = (lo << 4) | (unsigned)h;
                        p++;
                    }
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                break;
            }
            default: return false;
            }
        }
        else {
            /* 非转义内容按原始 UTF-8 字节直接拷贝，避免把 UTF-8 字节再次编码成 U+00XX */
            if (o + 1 >= cap) return false;
            out[o++] = *p++;
            continue;
        }
        if (cp < 0x80) {
            if (o + 1 >= cap) return false;
            out[o++] = (char)cp;
        }
        else if (cp < 0x800) {
            if (o + 2 >= cap) return false;
            out[o++] = (char)(0xC0 | (cp >> 6));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000) {
            if (o + 3 >= cap) return false;
            out[o++] = (char)(0xE0 | (cp >> 12));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
        else {
            if (o + 4 >= cap) return false;
            out[o++] = (char)(0xF0 | (cp >> 18));
            out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    if (*p != '"') return false;
    out[o] = '\0';
    return true;
}

static bool json_get_i64(const char* body, const char* key, long long* out) {
    const char* p = json_find_value(body, key);
    char* end = NULL;
    long long v;
    if (p == NULL) return false;
    v = _strtoi64(p, &end, 10);
    if (end == p) return false;
    if (out) *out = v;
    return true;
}

static bool json_get_bool(const char* body, const char* key, bool* out) {
    const char* p = json_find_value(body, key);
    if (p == NULL) return false;
    if (strncmp(p, "true", 4) == 0) { if (out) *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { if (out) *out = false; return true; }
    return false;
}

/* ---------------- 版本比较 ---------------- */

static bool parse_ver(const char* s, int v[3]) {
    if (s == NULL) return false;
    unsigned a = 0, b = 0, c = 0;
    char tail = 0;
    if (sscanf(s, "%u.%u.%u%c", &a, &b, &c, &tail) != 3) return false;
    if (a > 999999 || b > 999999 || c > 999999) return false;
    v[0] = (int)a; v[1] = (int)b; v[2] = (int)c;
    return true;
}

static int cmp_ver(const char* a, const char* b) {
    int va[3], vb[3];
    if (!parse_ver(a, va) || !parse_ver(b, vb)) return 0;
    for (int i = 0; i < 3; i++) {
        if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
    }
    return 0;
}

static bool valid_ver_str(const char* s) {
    int v[3];
    return parse_ver(s, v);
}

/* ---------------- 路径/配置/标记文件 ---------------- */

static bool update_get_base_key(struct context* ctx, wchar_t* base, size_t base_cap,
                                wchar_t* key, size_t key_cap) {
    wchar_t env[512];
    const wchar_t* src = NULL;
    wchar_t work[512];
    base[0] = L'\0';
    key[0] = L'\0';
    if (ctx == NULL) return false;
    src = ctx->update_url[0] != L'\0' ? ctx->update_url : ctx->telemetry_url;
    if (src == NULL || src[0] == L'\0') return false;
    StringCchCopyW(work, sizeof(work) / sizeof(work[0]), src);
    if (GetEnvironmentVariableW(L"JYB_UPDATE_URL", env, (DWORD)(sizeof(env) / sizeof(env[0]))) > 0) {
        StringCchCopyW(work, sizeof(work) / sizeof(work[0]), env);
    }
    size_t len = wcslen(work);
    while (len > 0 && (work[len - 1] == L'/' || work[len - 1] == L'\\')) {
        work[--len] = L'\0';
    }
    if (len >= 7 && _wcsicmp(work + len - 7, L"/ingest") == 0) {
        work[len - 7] = L'\0';
        len -= 7;
    }
    if (len >= 13 && _wcsicmp(work + len - 13, L"/update/check") == 0) {
        work[len - 13] = L'\0';
    }
    if (work[0] == L'\0') return false;
    StringCchCopyW(base, base_cap, work);

    if (ctx->update_key[0] != L'\0') {
        StringCchCopyW(key, key_cap, ctx->update_key);
    }
    if (GetEnvironmentVariableW(L"JYB_UPDATE_KEY", env, (DWORD)(sizeof(env) / sizeof(env[0]))) > 0) {
        StringCchCopyW(key, key_cap, env);
    }
    return key[0] != L'\0';
}

static void pending_path(wchar_t* out) {
    wchar_t base[MAX_PATH] = { 0 }, updates[MAX_PATH] = { 0 };
    if (!update_paths(base, updates)) { out[0] = L'\0'; return; }
    StringCchPrintfW(out, MAX_PATH, L"%s\\pending.ini", updates);
}

static void marker_path(wchar_t* out, const wchar_t* name) {
    wchar_t base[MAX_PATH] = { 0 }, updates[MAX_PATH] = { 0 };
    if (!update_paths(base, updates)) { out[0] = L'\0'; return; }
    StringCchPrintfW(out, MAX_PATH, L"%s\\%s", updates, name);
}

static void write_failed_marker(const wchar_t* version, const char* reason) {
    wchar_t p[MAX_PATH + 16];
    char reason8[200];
    wchar_t reasonw[200];
    marker_path(p, L"failed.ini");
    if (p[0] == L'\0') return;
    StringCchCopyA(reason8, sizeof(reason8), reason != NULL ? reason : "");
    utf8_to_wide(reason8, reasonw, (int)(sizeof(reasonw) / sizeof(reasonw[0])));
    WritePrivateProfileStringW(L"update", L"version", version ? version : L"", p);
    WritePrivateProfileStringW(L"update", L"reason", reasonw, p);
    WritePrivateProfileStringW(L"update", L"reported", L"0", p);
}

static bool file_matches_sha(const wchar_t* path, const char* want_sha, DWORD want_size) {
    char* buf = NULL;
    DWORD len = 0;
    char got[65];
    bool ok = false;
    if (!read_file_all(path, UPDATE_MAX_EXE, &buf, &len)) return false;
    if (len == want_size && sha256_hex(buf, len, got) && _stricmp(got, want_sha) == 0) ok = true;
    HeapFree(GetProcessHeap(), 0, buf);
    return ok;
}

/* ---------------- 启动早期：pending 替换 ---------------- */

bool update_apply_pending_early(bool background_mode) {
    wchar_t pending[MAX_PATH] = { 0 };
    wchar_t file[MAX_PATH] = { 0 };
    wchar_t version[32] = { 0 };
    wchar_t sha_w[65] = { 0 };
    wchar_t tmp[MAX_PATH] = { 0 };
    char sha[80] = { 0 };
    DWORD size = 0;
    wchar_t target[MAX_PATH] = { 0 };
    wchar_t cmd[2048] = { 0 };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD n;

    pending_path(pending);
    if (pending[0] == L'\0') return false;
    GetPrivateProfileStringW(L"update", L"version", L"", version, 32, pending);
    if (version[0] == L'\0') return false;
    GetPrivateProfileStringW(L"update", L"path", L"", file, MAX_PATH, pending);
    GetPrivateProfileStringW(L"update", L"sha256", L"", sha_w, 65, pending);
    size = (DWORD)GetPrivateProfileIntW(L"update", L"size", 0, pending);
    wide_to_utf8(sha_w, sha, sizeof(sha));

    {
        char pver8[32];
        wide_to_utf8(version, pver8, sizeof(pver8));
        if (!valid_ver_str(pver8)) {
            write_failed_marker(version, "bad pending version");
            DeleteFileW(pending);
            return false;
        }
        if (cmp_ver(pver8, JYB_VERSION_STR) <= 0) {
            DeleteFileW(pending);
            return false;
        }
    }
    if (file[0] == L'\0' || sha[0] == '\0' || size == 0 || !file_matches_sha(file, sha, size)) {
        write_failed_marker(version, "pending exe verify failed");
        DeleteFileW(pending);
        return false;
    }
    n = GetModuleFileNameW(NULL, target, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    if (background_mode) {
        StringCchPrintfW(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%s\" --apply-update \"%s\" %lu --background",
                         file, target, (unsigned long)GetCurrentProcessId());
    }
    else {
        StringCchPrintfW(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%s\" --apply-update \"%s\" %lu",
                         file, target, (unsigned long)GetCurrentProcessId());
    }
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(file, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        write_failed_marker(version, "launch update helper failed");
        DeleteFileW(pending);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool launch_exe_ex(const wchar_t* path, bool quoted_only, bool background_mode) {
    wchar_t cmd[MAX_PATH + 32];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    if (quoted_only) {
        if (background_mode) StringCchPrintfW(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%s\" --background", path);
        else StringCchPrintfW(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%s\"", path);
    }
    else StringCchCopyW(cmd, sizeof(cmd) / sizeof(cmd[0]), path);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static int update_helper_apply(const wchar_t* target, DWORD parent_pid, bool background_mode) {
    wchar_t self[MAX_PATH] = { 0 };
    wchar_t backup[MAX_PATH + 8] = { 0 };
    wchar_t tmp[MAX_PATH + 8] = { 0 };
    wchar_t pending[MAX_PATH] = { 0 };
    wchar_t version[32] = { 0 };
    wchar_t old_version[32] = { 0 };
    wchar_t applied[MAX_PATH + 16] = { 0 };
    HANDLE parent;
    DWORD wait_rc;
    bool replaced = false;

    if (target == NULL || target[0] == L'\0') return 1;
    if (GetModuleFileNameW(NULL, self, MAX_PATH) == 0) return 1;
    parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    if (parent != NULL) {
        wait_rc = WaitForSingleObject(parent, 30000);
        CloseHandle(parent);
        if (wait_rc != WAIT_OBJECT_0) {
            write_failed_marker(JYB_VERSION_WSTR, "old process did not exit");
            return 1;
        }
    }
    StringCchPrintfW(backup, sizeof(backup) / sizeof(backup[0]), L"%s.bak", target);
    StringCchPrintfW(tmp, sizeof(tmp) / sizeof(tmp[0]), L"%s.new", target);
    pending_path(pending);
    if (pending[0] != L'\0') {
        GetPrivateProfileStringW(L"update", L"version", L"", version, 32, pending);
        GetPrivateProfileStringW(L"update", L"old_version", L"", old_version, 32, pending);
    }
    if (version[0] == L'\0') StringCchCopyW(version, sizeof(version) / sizeof(version[0]), JYB_VERSION_WSTR);

    DeleteFileW(backup);
    if (!MoveFileExW(target, backup, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        write_failed_marker(version, "backup old exe failed");
        launch_exe_ex(target, true, background_mode);
        return 1;
    }
    DeleteFileW(tmp);
    if (!CopyFileW(self, tmp, FALSE)) {
        MoveFileExW(backup, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        write_failed_marker(version, "copy new exe failed");
        launch_exe_ex(target, true, background_mode);
        return 1;
    }
    if (!MoveFileExW(tmp, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        MoveFileExW(backup, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        write_failed_marker(version, "replace exe failed");
        launch_exe_ex(target, true, background_mode);
        return 1;
    }
    replaced = true;
    if (!replaced || !launch_exe_ex(target, true, background_mode)) {
        /* 新 exe 起不来：恢复旧版再启动 */
        DeleteFileW(target);
        if (!MoveFileExW(backup, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            CopyFileW(backup, target, FALSE);
        }
        write_failed_marker(version, "launch new exe failed");
        launch_exe_ex(target, true, background_mode);
        return 1;
    }
    /* 启动成功：写 applied 标记，旧 host 会在下次启动时记录/提示并清理 .bak */
    marker_path(applied, L"applied.ini");
    if (applied[0] != L'\0') {
        WritePrivateProfileStringW(L"update", L"version", version, applied);
        WritePrivateProfileStringW(L"update", L"old_version", old_version, applied);
        WritePrivateProfileStringW(L"update", L"result", L"ok", applied);
    }
    if (pending[0] != L'\0') DeleteFileW(pending);
    return 0;
}

int update_try_command_line(void) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = -1;
    if (argv != NULL) {
        if (argc >= 4 && _wcsicmp(argv[1], L"--apply-update") == 0) {
            DWORD pid = (DWORD)wcstoul(argv[3], NULL, 10);
            bool background_mode = (argc >= 5 && _wcsicmp(argv[4], L"--background") == 0);
            rc = update_helper_apply(argv[2], pid, background_mode);
        }
        LocalFree(argv);
    }
    return rc;
}

/* ---------------- 启动日志/提示 ---------------- */

void update_after_tel_init(struct context* ctx) {
    wchar_t p[MAX_PATH + 16] = { 0 };
    wchar_t version[32] = { 0 };
    wchar_t old_version[32] = { 0 };
    wchar_t reason[200] = { 0 };
    wchar_t reported[8] = { 0 };
    char ver8[64], old8[64], reason8[240], msg[200];
    (void)ctx;
    g_startup_balloon[0] = L'\0';
    g_startup_applied = false;

    marker_path(p, L"failed.ini");
    if (p[0] != L'\0') {
        GetPrivateProfileStringW(L"update", L"reported", L"", reported, 8, p);
        GetPrivateProfileStringW(L"update", L"version", L"", version, 32, p);
        GetPrivateProfileStringW(L"update", L"reason", L"", reason, 200, p);
        if (wcscmp(reported, L"1") != 0 && reason[0] != L'\0') {
            wide_to_utf8(version, ver8, sizeof(ver8));
            wide_to_utf8(reason, reason8, sizeof(reason8));
            StringCchPrintfA(msg, sizeof(msg), "apply failed: %s", reason8);
            tel_event(TEL_LVL_WARN, "update.apply_fail", "", msg, 0, 0, 0);
            StringCchPrintfW(g_startup_balloon, sizeof(g_startup_balloon) / sizeof(g_startup_balloon[0]),
                             L"上次自动更新到 v%s 失败，当前仍运行旧版本（%ls）", version, reason);
            g_startup_balloon_flags = NIIF_WARNING;
            WritePrivateProfileStringW(L"update", L"reported", L"1", p);
        }
    }

    marker_path(p, L"applied.ini");
    if (p[0] != L'\0') {
        GetPrivateProfileStringW(L"update", L"version", L"", version, 32, p);
        GetPrivateProfileStringW(L"update", L"old_version", L"", old_version, 32, p);
        if (version[0] != L'\0') {
            wide_to_utf8(version, ver8, sizeof(ver8));
            wide_to_utf8(old_version, old8, sizeof(old8));
            StringCchPrintfA(msg, sizeof(msg), "applied %s", ver8);
            tel_event(TEL_LVL_INFO, "update.apply_ok", "", msg, 0, 0, 0);
            g_startup_applied = true;
            if (g_startup_balloon[0] == L'\0') {
                StringCchPrintfW(g_startup_balloon, sizeof(g_startup_balloon) / sizeof(g_startup_balloon[0]),
                                 L"已自动更新到 v%s（之前 %ls）", version, old_version[0] ? old_version : L"旧版本");
                g_startup_balloon_flags = NIIF_INFO;
            }
        }
    }
}

void update_ui_ready(struct context* ctx) {
    if (ctx == NULL) return;
    if (g_startup_balloon[0] != L'\0') {
        notify_balloon_now(ctx, L"JiYuBlind - 更新", g_startup_balloon, g_startup_balloon_flags);
        g_startup_balloon[0] = L'\0';
    }
    if (g_startup_applied) {
        wchar_t p[MAX_PATH + 16] = { 0 };
        wchar_t target[MAX_PATH] = { 0 };
        wchar_t bak[MAX_PATH + 8] = { 0 };
        marker_path(p, L"applied.ini");
        if (p[0] != L'\0') DeleteFileW(p);
        if (GetModuleFileNameW(NULL, target, MAX_PATH) > 0) {
            StringCchPrintfW(bak, sizeof(bak) / sizeof(bak[0]), L"%s.bak", target);
            DeleteFileW(bak);
        }
        g_startup_applied = false;
    }
}

/* ---------------- 更新检查/下载 ---------------- */

static void set_update_text(const wchar_t* text) {
    notify_set_update_text(text);
}

static void handle_notice(struct context* ctx, const wchar_t* notice) {
    wchar_t state[MAX_PATH + 16] = { 0 };
    wchar_t last[240] = { 0 };
    marker_path(state, L"state.ini");
    if (state[0] == L'\0') return;
    GetPrivateProfileStringW(L"update", L"last_notice", L"", last, 240, state);
    if (wcscmp(last, notice) == 0) return;
    WritePrivateProfileStringW(L"update", L"last_notice", notice, state);
    notify_set_notice_text(notice);
    if (notice[0] != L'\0') {
        char n8[240];
        wide_to_utf8(notice, n8, sizeof(n8));
        tel_event(TEL_LVL_INFO, "update.notice", "", "notice updated", 0, 0, 0);
        notify_balloon_async(ctx, L"JiYuBlind 公告", notice, NIIF_INFO);
    }
}

static void update_check_and_download(struct context* ctx, bool manual) {
    wchar_t base[512] = { 0 };
    wchar_t key[128] = { 0 };
    wchar_t url[1024] = { 0 };
    wchar_t headers[256] = { 0 };
    struct jyb_http_resp resp;
    DWORD err = 0;
    char ver8[64], channel8[64], arch8[16], sha[80], notice8[300], notes8[300];
    wchar_t noticew[300];
    wchar_t channelw[64] = { 0 };
    wchar_t archw[16] = { 0 };
    wchar_t versionw[32] = { 0 };
    const char* arch = (sizeof(void*) == 8) ? "x64" : "x86";
    char rel_channel[64] = { 0 };
    char rel_arch[16] = { 0 };
    char rel_version[64] = { 0 };

    if (ctx == NULL) return;
    if (!ctx->update_enabled) {
        if (manual) set_update_text(L"检查更新失败（更新已禁用）");
        return;
    }
    if (!update_get_base_key(ctx, base, sizeof(base) / sizeof(base[0]),
                             key, sizeof(key) / sizeof(key[0]))) {
        if (manual) set_update_text(L"未配置更新地址或更新密钥");
        return;
    }

    wide_to_utf8(ctx->update_channel[0] ? ctx->update_channel : L"friends",
                 channel8, sizeof(channel8));
    for (char* p = channel8; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) {
            strcpy(channel8, "friends");
            break;
        }
    }

    utf8_to_wide(channel8, channelw, (int)(sizeof(channelw) / sizeof(channelw[0])));
    utf8_to_wide(arch, archw, (int)(sizeof(archw) / sizeof(archw[0])));
    StringCchPrintfW(url, sizeof(url) / sizeof(url[0]),
                     L"%s/update/check?channel=%s&arch=%s&version=%s",
                     base, channelw, archw, JYB_VERSION_WSTR);
    StringCchPrintfW(headers, sizeof(headers) / sizeof(headers[0]),
                     L"X-JYB-Update-Key: %s\r\nAccept: application/json\r\n", key);
    ZeroMemory(&resp, sizeof(resp));
    if (!jyb_http_get(url, headers, 20000, UPDATE_MAX_MANIFEST, &resp, &err)) {
        char msg[96];
        wchar_t text[128];
        StringCchPrintfA(msg, sizeof(msg), "request failed err=%lu", (unsigned long)err);
        tel_event(TEL_LVL_WARN, "update.check", "", msg, 0, 0, 0);
        if (err == ERROR_OUTOFMEMORY || err == ERROR_NOT_ENOUGH_MEMORY) {
            StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                             L"检查更新失败（内部错误 %lu）", (unsigned long)err);
        }
        else {
            StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                             L"检查更新失败（网络/服务错误 %lu）", (unsigned long)err);
        }
        set_update_text(text);
        return;
    }
    if (resp.status == 204) {
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_INFO, "update.check", "", "no release", 0, 0, 0);
        set_update_text(L"当前已是最新版本（服务端暂无发布包）");
        return;
    }
    if (resp.status != 200) {
        char msg[64];
        StringCchPrintfA(msg, sizeof(msg), "http %lu", (unsigned long)resp.status);
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_WARN, "update.check", "", msg, (long)resp.status, 0, 0);
        set_update_text(L"检查更新失败（服务端返回异常）");
        return;
    }
    if (!verify_manifest_signature(resp.body, resp.body_len, resp.sig)) {
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_WARN, "update.verify_fail", "", "manifest signature invalid", 0, 0, 0);
        set_update_text(L"更新清单签名无效，已拒绝");
        return;
    }

    ver8[0] = arch8[0] = sha[0] = notice8[0] = notes8[0] = '\0';
    rel_channel[0] = rel_arch[0] = rel_version[0] = '\0';
    if (!json_get_string(resp.body, "version", ver8, sizeof(ver8)) ||
        !json_get_string(resp.body, "channel", rel_channel, sizeof(rel_channel)) ||
        !json_get_string(resp.body, "arch", rel_arch, sizeof(rel_arch)) ||
        !json_get_string(resp.body, "sha256", sha, sizeof(sha))) {
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_WARN, "update.verify_fail", "", "manifest fields missing", 0, 0, 0);
        set_update_text(L"更新清单缺少必要字段，已拒绝");
        return;
    }
    if (_stricmp(rel_channel, channel8) != 0 || _stricmp(rel_arch, arch) != 0 ||
        !valid_ver_str(ver8)) {
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_WARN, "update.verify_fail", "", "manifest channel/arch mismatch", 0, 0, 0);
        set_update_text(L"更新清单通道/架构不匹配，已拒绝");
        return;
    }
    utf8_to_wide(ver8, versionw, (int)(sizeof(versionw) / sizeof(versionw[0])));
    long long size_ll = 0;
    if (!json_get_i64(resp.body, "size", &size_ll) || size_ll <= 0 || size_ll > UPDATE_MAX_EXE ||
        strlen(sha) != 64) {
        jyb_http_resp_free(&resp);
        tel_event(TEL_LVL_WARN, "update.verify_fail", "", "manifest size/sha invalid", 0, 0, 0);
        set_update_text(L"更新清单大小/哈希无效，已拒绝");
        return;
    }
    json_get_string(resp.body, "notice", notice8, sizeof(notice8));
    json_get_string(resp.body, "notes", notes8, sizeof(notes8));
    utf8_to_wide(notice8, noticew, (int)(sizeof(noticew) / sizeof(noticew[0])));
    handle_notice(ctx, noticew);

    {
        long long iv = 0;
        if (json_get_i64(resp.body, "check_interval_min", &iv) && iv >= 30 && iv <= 1440) {
            g_server_interval_min = (int)iv;
        }
    }

    {
        int cmp = cmp_ver(ver8, JYB_VERSION_STR);
        if (cmp <= 0) {
            char msg[96];
            StringCchPrintfA(msg, sizeof(msg), "up to date %s", JYB_VERSION_STR);
            tel_event(TEL_LVL_INFO, "update.check", "", msg, cmp == 0 ? 0 : -1, 0, 0);
            wchar_t text[128];
            StringCchPrintfW(text, sizeof(text) / sizeof(text[0]), L"当前已是最新版本 v" JYB_VERSION_WSTR);
            set_update_text(text);
            jyb_http_resp_free(&resp);
            return;
        }

        /* 这个版本上次替换失败过：不重复下载，等更高版本 */
        {
            wchar_t failed[MAX_PATH + 16] = { 0 };
            wchar_t failed_ver[32] = { 0 };
            marker_path(failed, L"failed.ini");
            if (failed[0] != L'\0') {
                GetPrivateProfileStringW(L"update", L"version", L"", failed_ver, 32, failed);
                if (wcscmp(failed_ver, versionw) == 0) {
                    char msg[96];
                    StringCchPrintfA(msg, sizeof(msg), "skip failed version %s", ver8);
                    tel_event(TEL_LVL_INFO, "update.check", "", msg, 0, 0, 0);
                    set_update_text(L"上次更新失败，等待更高版本");
                    jyb_http_resp_free(&resp);
                    return;
                }
            }
        }

        /* 已经下载好同一个版本就不重复拉流量 */
        {
            wchar_t pending[MAX_PATH] = { 0 };
            wchar_t p_ver[32] = { 0 };
            wchar_t p_path[MAX_PATH] = { 0 };
            wchar_t p_sha[65] = { 0 };
            wchar_t updates[MAX_PATH] = { 0 }, base_dir[MAX_PATH] = { 0 };
            wchar_t exe_path[MAX_PATH] = { 0 };
            char p_sha8[80];
            bool staged = false;
            update_paths(base_dir, updates);
            StringCchPrintfW(pending, MAX_PATH, L"%s\\pending.ini", updates);
            GetPrivateProfileStringW(L"update", L"version", L"", p_ver, 32, pending);
            GetPrivateProfileStringW(L"update", L"path", L"", p_path, MAX_PATH, pending);
            GetPrivateProfileStringW(L"update", L"sha256", L"", p_sha, 65, pending);
            wide_to_utf8(p_sha, p_sha8, sizeof(p_sha8));
            if (wcscmp(p_ver, versionw) == 0 && file_matches_sha(p_path, p_sha8, (DWORD)size_ll)) {
                staged = true;
            }
            if (!staged) {
                wchar_t dl_url[1024] = { 0 };
                struct jyb_http_resp dl;
                DWORD derr = 0;
                char got_sha[65];
                StringCchPrintfW(dl_url, sizeof(dl_url) / sizeof(dl_url[0]),
                                 L"%s/update/download?channel=%s&arch=%s&version=%s",
                                 base, channelw, archw, versionw);
                ZeroMemory(&dl, sizeof(dl));
                tel_event(TEL_LVL_INFO, "update.download", "", "start download",
                          (long)size_ll, 0, 0);
                if (!jyb_http_get(dl_url, headers, 60000, (DWORD)size_ll, &dl, &derr)) {
                    char msg[96];
                    StringCchPrintfA(msg, sizeof(msg), "download failed err=%lu", (unsigned long)derr);
                    tel_event(TEL_LVL_WARN, "update.download", "", msg, 0, 0, 0);
                    set_update_text(L"新版本下载失败，将在稍后重试");
                    jyb_http_resp_free(&resp);
                    return;
                }
                if (dl.status == 304) {
                    jyb_http_resp_free(&dl);
                    jyb_http_resp_free(&resp);
                    return;
                }
                if (dl.status != 200 || dl.body_len != (DWORD)size_ll ||
                    !sha256_hex(dl.body, dl.body_len, got_sha) ||
                    _stricmp(got_sha, sha) != 0) {
                    char msg[96];
                    StringCchPrintfA(msg, sizeof(msg), "download verify failed http=%lu len=%lu",
                                     (unsigned long)dl.status, (unsigned long)dl.body_len);
                    jyb_http_resp_free(&dl);
                    jyb_http_resp_free(&resp);
                    tel_event(TEL_LVL_WARN, "update.verify_fail", "", msg, 0, 0, 0);
                    set_update_text(L"下载的新版本校验失败，已丢弃");
                    return;
                }
                StringCchPrintfW(exe_path, sizeof(exe_path) / sizeof(exe_path[0]),
                                 L"%s\\JiYuBlind-%s-%s.exe", updates, versionw, archw);
                if (!write_file_atomic(exe_path, dl.body, dl.body_len)) {
                    jyb_http_resp_free(&dl);
                    jyb_http_resp_free(&resp);
                    tel_event(TEL_LVL_WARN, "update.download", "", "write file failed", 0, 0, 0);
                    set_update_text(L"新版本保存失败");
                    return;
                }
                jyb_http_resp_free(&dl);
                /* 写 pending.ini（先 tmp 再替换） */
                {
                    wchar_t tmp_pending[MAX_PATH + 8];
                    wchar_t size_w[32];
                    wchar_t oldw[16];
                    wchar_t shaw[80];
                    StringCchPrintfW(tmp_pending, sizeof(tmp_pending) / sizeof(tmp_pending[0]),
                                     L"%s\\pending.tmp", updates);
                    DeleteFileW(tmp_pending);
                    StringCchPrintfW(size_w, sizeof(size_w) / sizeof(size_w[0]), L"%lld", size_ll);
                    size_w[31] = L'\0';
                    utf8_to_wide(JYB_VERSION_STR, oldw, 16);
                    utf8_to_wide(sha, shaw, (int)(sizeof(shaw) / sizeof(shaw[0])));
                    WritePrivateProfileStringW(L"update", L"version", versionw, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"channel", ctx->update_channel, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"arch", archw, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"sha256", shaw, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"size", size_w, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"path", exe_path, tmp_pending);
                    WritePrivateProfileStringW(L"update", L"old_version", oldw, tmp_pending);
                    if (!MoveFileExW(tmp_pending, pending, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                        DeleteFileW(tmp_pending);
                        DeleteFileW(exe_path);
                        jyb_http_resp_free(&resp);
                        tel_event(TEL_LVL_WARN, "update.download", "", "write pending failed", 0, 0, 0);
                        set_update_text(L"新版本保存失败");
                        return;
                    }
                }
            }
            char msg[96];
            StringCchPrintfA(msg, sizeof(msg), "staged %s", ver8);
            tel_event(TEL_LVL_INFO, "update.staged", "", msg, (long)size_ll, 0, 0);
            {
                wchar_t text[160];
                StringCchPrintfW(text, sizeof(text) / sizeof(text[0]),
                                 L"发现新版本 v%s，已下载，将在下次启动自动更新", versionw);
                set_update_text(text);
                notify_balloon_async(ctx, L"JiYuBlind - 更新", text, NIIF_INFO);
            }
        }
    }
    jyb_http_resp_free(&resp);
}

/* 上面 pending 写入用到的本地辅助：把 UTF-8 的 sha 转宽字符 */
static DWORD WINAPI update_worker_proc(LPVOID param) {
    struct context* ctx = (struct context*)param;
    HANDLE handles[2];
    DWORD delay = 20000 + (GetTickCount() % 45000);
    handles[0] = g_update_stop;
    handles[1] = g_update_trigger;
    for (;;) {
        DWORD rc = WaitForMultipleObjects(2, handles, FALSE, delay);
        bool manual = false;
        if (rc == WAIT_OBJECT_0) break;
        if (rc == WAIT_OBJECT_0 + 1) manual = true;
        update_check_and_download(ctx, manual);

        int minutes = ctx->update_check_interval_min > 0 ? ctx->update_check_interval_min : 360;
        if (g_server_interval_min >= 30 && g_server_interval_min <= 1440) minutes = g_server_interval_min;
        if (minutes < 60) minutes = 60;
        if (minutes > 1440) minutes = 1440;
        {
            DWORD ms = (DWORD)minutes * 60000u;
            DWORD jitter = GetTickCount() % 60000u;
            delay = ms + jitter;
        }
    }
    return 0;
}

void update_init(struct context* ctx) {
    if (ctx == NULL || g_update_thread != NULL) return;
    g_update_ctx = ctx;
    g_update_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_update_trigger = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_update_stop == NULL || g_update_trigger == NULL) return;
    g_update_thread = CreateThread(NULL, 0, update_worker_proc, ctx, 0, NULL);
}

void update_shutdown(struct context* ctx) {
    (void)ctx;
    if (g_update_stop != NULL) SetEvent(g_update_stop);
    if (g_update_thread != NULL) {
        WaitForSingleObject(g_update_thread, 20000);
        CloseHandle(g_update_thread);
        g_update_thread = NULL;
    }
    if (g_update_stop != NULL) { CloseHandle(g_update_stop); g_update_stop = NULL; }
    if (g_update_trigger != NULL) { CloseHandle(g_update_trigger); g_update_trigger = NULL; }
    g_update_ctx = NULL;
}

void update_trigger_check(struct context* ctx) {
    (void)ctx;
    if (g_update_trigger != NULL) {
        notify_set_update_text(L"正在检查更新…");
        SetEvent(g_update_trigger);
    }
    else {
        notify_set_update_text(L"检查更新失败（后台线程未启动）");
    }
}
