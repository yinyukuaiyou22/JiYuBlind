// inject_dll.c —— DLL 注入路径（主路径）；失败时上层会回退到 shellcode
//
// 流程：内嵌 payload → 释放到 %LOCALAPPDATA%\JiYuBlind\payload →
//       目标进程 LoadLibraryW → 找到远端模块基址 → 解析 PE 导出表取 JybApply 的 RVA →
//       把 {hwnd, affinity} 写进目标内存 → CreateRemoteThread 调用
//
// 跨架构要点：64 位宿主往 32 位目标注入时，拿不到 32 位 LoadLibraryW 地址，
//            必须解析 SysWOW64\kernel32.dll 的导出 RVA，再叠加目标进程里 kernel32 的基址。

#define _CRT_SECURE_NO_WARNINGS

#include "lilith_is_all_you_need.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include "telemetry.h"

/* 来自 core_implement.c */
ULONG_PTR get_target_proc_dll_base(HANDLE proc_handle, DWORD pid, const wchar_t* target_mod_name);

/* 与 payload 里的 JYB_ARGS 必须逐字节一致：hwnd 固定 8 字节，
   否则 32 位 payload 会把 affinity 读到偏移 4（句柄高位）、变成 WDA_NONE */
typedef struct jyb_args {
    ULONGLONG hwnd;
    DWORD     affinity;
    DWORD     owner_pid;   /* 宿主 pid：载荷据此在宿主退出后自动收手 */
} jyb_args;

static DWORD g_dll_last_err = 0;

/* 诊断日志：失败步骤一律进结构化日志；JYB_INJECT_LOG=1 时额外写 %TEMP%\jyb_inject_log.txt */
static void jyb_log(const wchar_t* step, BOOL ok, DWORD err) {
    wchar_t path[MAX_PATH] = { 0 };
    FILE* f;
    if (!ok) {
        if (err != 0) g_dll_last_err = err;
        /* step 都是 ASCII 常量，转成 UTF-8 后直接作为 msg，宿主侧按 ev+msg 分组 */
        char step_u8[64] = { 0 };
        int n = WideCharToMultiByte(CP_UTF8, 0, step, -1, step_u8, (int)sizeof(step_u8), NULL, NULL);
        if (n <= 0) step_u8[0] = '\0';
        tel_event(TEL_LVL_WARN, "inject.fail", "", step_u8, (long)err, 0, 0);
    }
    if (GetEnvironmentVariableW(L"JYB_INJECT_LOG", path, 8) == 0) return;
    GetTempPathW(MAX_PATH, path);
    StringCchCatW(path, MAX_PATH, L"jyb_inject_log.txt");
    f = _wfopen(path, L"a");
    if (f == NULL) return;
    fwprintf(f, L"%-34ls ok=%d err=%lu\n", step, (int)ok, (unsigned long)err);
    fclose(f);
}


/* ---------------- 极简 PE 解析（只看导出表，32/64 通用） ---------------- */

typedef struct pe_view {
    const BYTE* img;
    size_t      size;
    DWORD       exp_rva;
} pe_view;

static bool pe_open(const BYTE* img, size_t size, pe_view* v) {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)img;
    DWORD nt_off, opt_off, dir_off;
    WORD magic;

    if (img == NULL || size < sizeof(IMAGE_DOS_HEADER)) return false;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    nt_off = (DWORD)dos->e_lfanew;
    if (size < (size_t)nt_off + 4 + sizeof(IMAGE_FILE_HEADER)) return false;
    if (*(const DWORD*)(img + nt_off) != IMAGE_NT_SIGNATURE) return false;

    opt_off = nt_off + 4 + (DWORD)sizeof(IMAGE_FILE_HEADER);
    if (size < (size_t)opt_off + 2) return false;
    magic = *(const WORD*)(img + opt_off);
    /* 数据目录起点：可选头里 DataDirectory 的偏移，PE32 = 96，PE32+ = 112 */
    dir_off = opt_off + ((magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) ? 112u : 96u);
    if (size < (size_t)dir_off + 8) return false;

    v->img = img;
    v->size = size;
    v->exp_rva = *(const DWORD*)(img + dir_off);      /* DataDirectory[0] = Export */
    return v->exp_rva != 0;
}

static DWORD pe_rva2off(const pe_view* v, DWORD rva) {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)v->img;
    DWORD nt_off = (DWORD)dos->e_lfanew;
    const IMAGE_FILE_HEADER* fh = (const IMAGE_FILE_HEADER*)(v->img + nt_off + 4);
    const IMAGE_SECTION_HEADER* sec = (const IMAGE_SECTION_HEADER*)
        (v->img + nt_off + 4 + sizeof(IMAGE_FILE_HEADER) + fh->SizeOfOptionalHeader);
    WORD i;

    for (i = 0; i < fh->NumberOfSections; i++) {
        DWORD va = sec[i].VirtualAddress;
        DWORD vs = sec[i].Misc.VirtualSize;
        if (rva >= va && rva < va + vs) {
            return rva - va + sec[i].PointerToRawData;
        }
    }
    return rva; /* 落在头部里的直接映射 */
}

static DWORD pe_find_export(const pe_view* v, const char* name) {
    DWORD off = pe_rva2off(v, v->exp_rva);
    const IMAGE_EXPORT_DIRECTORY* ed;
    const DWORD* names;
    const WORD*  ords;
    const DWORD* funcs;
    DWORD i;

    if (off == 0 || (size_t)off + sizeof(IMAGE_EXPORT_DIRECTORY) > v->size) return 0;
    ed = (const IMAGE_EXPORT_DIRECTORY*)(v->img + off);
    names = (const DWORD*)(v->img + pe_rva2off(v, ed->AddressOfNames));
    ords = (const WORD*)(v->img + pe_rva2off(v, ed->AddressOfNameOrdinals));
    funcs = (const DWORD*)(v->img + pe_rva2off(v, ed->AddressOfFunctions));

    for (i = 0; i < ed->NumberOfNames; i++) {
        const char* n = (const char*)(v->img + pe_rva2off(v, names[i]));
        if (n != NULL && strcmp(n, name) == 0) {
            return funcs[ords[i]];
        }
    }
    return 0;
}

/* ---------------- 内嵌 payload ---------------- */

static const BYTE* payload_bytes(bool want64, DWORD* out_size) {
    HINSTANCE self = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(self, MAKEINTRESOURCEW(want64 ? IDR_PAYLOAD64 : IDR_PAYLOAD32), RT_RCDATA);
    HGLOBAL glob;
    if (res == NULL) return NULL;
    glob = LoadResource(self, res);
    if (glob == NULL) return NULL;
    *out_size = SizeofResource(self, res);
    return (const BYTE*)LockResource(glob);
}

/* 载荷目录：%LOCALAPPDATA%\JiYuBlind\payload。
   服务/受限环境没有 LOCALAPPDATA 时退回 %TEMP%，路径仍然固定。 */
static bool payload_dir(wchar_t* out, size_t cap) {
    wchar_t base[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    size_t len;

    if (n == 0 || n >= MAX_PATH) {
        if (GetTempPathW(MAX_PATH, base) == 0) return false;
    }
    len = wcslen(base);
    while (len > 0 && (base[len - 1] == L'\\' || base[len - 1] == L'/')) {
        base[--len] = 0;
    }

    if (FAILED(StringCchPrintfW(out, cap, L"%s\\JiYuBlind", base))) return false;
    CreateDirectoryW(out, NULL);   /* 已存在时返回 ERROR_ALREADY_EXISTS，忽略 */
    if (FAILED(StringCchPrintfW(out, cap, L"%s\\JiYuBlind\\payload", base))) return false;
    if (!CreateDirectoryW(out, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

/* FNV-1a 64：只用来生成稳定文件名，防篡改靠下面的逐字节比对 */
static ULONGLONG payload_hash(const BYTE* data, DWORD size) {
    ULONGLONG h = 1469598103934665603ull;
    DWORD i;
    for (i = 0; i < size; i++) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h;
}

static bool file_matches_blob(const wchar_t* path, const BYTE* data, DWORD size) {
    HANDLE file;
    LARGE_INTEGER sz;
    BYTE* buf;
    DWORD got = 0;
    bool ok = false;

    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return false;
    if (GetFileSizeEx(file, &sz) && sz.QuadPart == (LONGLONG)size) {
        buf = (BYTE*)malloc(size);
        if (buf != NULL) {
            if (ReadFile(file, buf, size, &got, NULL) && got == size) {
                ok = (memcmp(buf, data, size) == 0);
            }
            free(buf);
        }
    }
    CloseHandle(file);
    return ok;
}

/* 把内嵌 payload 落到 %LOCALAPPDATA%\JiYuBlind\payload\jyb_payload_<位数>_<内容哈希>.dll。
 *
 * 已加载过的进程由 find_remote_payload 按模块名前缀找到，不再落盘；
 * 需要落盘时优先复用稳定路径：同名文件必须和内嵌资源逐字节一致才复用，
 * 不一致就删掉重写。这样既不会每次注入都往 %TEMP% 扔一个新 DLL（dropper
 * 特征），也不会被同用户进程预置同名 DLL（内容比对会拒绝）。
 *
 * 稳定文件被占用/删不掉时，退回“随机名 + CREATE_NEW”的临时文件；
 * is_temp 告诉调用方这次落的是不是临时文件（失败时要删）。
 */
static bool payload_prepare(bool want64, wchar_t* out, size_t cap, bool* is_temp) {
    const BYTE* data;
    DWORD size = 0;
    wchar_t dir[MAX_PATH] = { 0 };
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD written = 0;
    ULONGLONG hash;
    int attempt;

    if (is_temp) *is_temp = false;
    data = payload_bytes(want64, &size);
    if (data == NULL || size == 0) return false;

    hash = payload_hash(data, size);

    if (payload_dir(dir, MAX_PATH)) {
        if (FAILED(StringCchPrintfW(out, cap, L"%s\\jyb_payload_%s_%08lx%08lx.dll",
                                    dir, want64 ? L"64" : L"32",
                                    (unsigned long)(hash >> 32),
                                    (unsigned long)(hash & 0xFFFFFFFFu)))) {
            return false;
        }
        for (attempt = 0; attempt < 4; ++attempt) {
            file = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, NULL);
            if (file != INVALID_HANDLE_VALUE) break;
            if (GetLastError() != ERROR_FILE_EXISTS) break;
            /* 已存在：内容一致就复用；不一致说明被预置/写坏，删掉重试 */
            if (file_matches_blob(out, data, size)) return true;
            if (!DeleteFileW(out)) break;
        }
        if (file != INVALID_HANDLE_VALUE) {
            if (!WriteFile(file, data, size, &written, NULL) || written != size) {
                CloseHandle(file);
                DeleteFileW(out);
                return false;
            }
            FlushFileBuffers(file);
            CloseHandle(file);
            return true;
        }
    }

    /* 稳定路径不可用（目录建不了 / 文件被占用且内容不对）：退回临时随机名。
       前缀仍用 jyb_payload_，find_remote_payload 才能按前缀找到模块。 */
    {
        wchar_t temp[MAX_PATH] = { 0 };
        DWORD temp_len = GetTempPathW(MAX_PATH, temp);
        ULONG64 random_value = 0;

        if (temp_len == 0 || temp_len >= MAX_PATH) return false;
        for (attempt = 0; attempt < 8; ++attempt) {
            if (BCryptGenRandom(NULL, (PUCHAR)&random_value, (ULONG)sizeof(random_value),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
                return false;
            }
            if (FAILED(StringCchPrintfW(out, cap, L"%sjyb_payload_tmp_%s_%08lx%08lx.dll",
                                        temp, want64 ? L"64" : L"32",
                                        (unsigned long)(random_value & 0xFFFFFFFFu),
                                        (unsigned long)(random_value >> 32)))) {
                return false;
            }
            file = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY, NULL);
            if (file != INVALID_HANDLE_VALUE) break;
            if (GetLastError() != ERROR_FILE_EXISTS) return false;
        }
        if (file == INVALID_HANDLE_VALUE) return false;

        if (!WriteFile(file, data, size, &written, NULL) || written != size) {
            CloseHandle(file);
            DeleteFileW(out);
            return false;
        }
        CloseHandle(file);
        if (is_temp) *is_temp = true;
        return true;
    }
}

/* 在目标任务里按前缀找已加载的载荷，避免重复 LoadLibrary */
static HMODULE find_remote_payload(HANDLE proc, bool target32) {
    HMODULE mods[1024];
    DWORD need = 0;
    DWORD filter = target32 ? LIST_MODULES_32BIT : LIST_MODULES_64BIT;
    wchar_t name[MAX_PATH];
    DWORD cnt, i;

    if (!EnumProcessModulesEx(proc, mods, sizeof(mods), &need, filter)) return NULL;
    cnt = need / sizeof(HMODULE);
    for (i = 0; i < cnt; i++) {
        if (GetModuleBaseNameW(proc, mods[i], name, MAX_PATH)) {
            if (_wcsnicmp(name, L"jyb_payload_", 12) == 0) return mods[i];
        }
    }
    return NULL;
}

/* ---------------- 远端加载 DLL ---------------- */

static DWORD export_rva_of_system_dll(const wchar_t* dll_path, const char* fn) {
    HANDLE file;
    DWORD size = 0, got = 0, rva = 0;
    BYTE* buf;
    pe_view v;

    file = CreateFileW(dll_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    size = GetFileSize(file, NULL);
    if (size == 0 || size == INVALID_FILE_SIZE) { CloseHandle(file); return 0; }
    buf = (BYTE*)malloc(size);
    if (buf == NULL) { CloseHandle(file); return 0; }
    if (ReadFile(file, buf, size, &got, NULL) && got == size) {
        if (pe_open(buf, size, &v)) {
            rva = pe_find_export(&v, fn);
        }
    }
    free(buf);
    CloseHandle(file);
    return rva;
}

/* ---------------- 对外入口 ---------------- */

bool inject_via_dll(HANDLE proc_handle, DWORD pid, HWND target_hwnd, DWORD affinity, bool target_is_wow64, DWORD* out_err) {
    wchar_t dll_path[MAX_PATH] = { 0 };
    const BYTE* data;
    DWORD data_size = 0, export_rva;
    SIZE_T path_bytes;
    LPVOID remote_path = NULL;
    LPVOID remote_args = NULL;
    HMODULE k32_base;
    DWORD loadlib_rva;
    HANDLE thread;
    jyb_args args;
    pe_view v;
    HMODULE remote_base = NULL;
    bool wrote_file = false;
    bool payload_temp = false;
    bool load_thread_started = false;
    bool load_thread_done = false;
    bool args_thread_started = false;
    bool args_thread_done = false;
    bool ok = false;
    bool want64 = !target_is_wow64;

    g_dll_last_err = 0;
    if (out_err) *out_err = 0;
    if (proc_handle == NULL || target_hwnd == NULL) {
        if (out_err) *out_err = ERROR_INVALID_PARAMETER;
        return false;
    }

    /* 0) 载荷已经在这个进程里了？那就只调一次导出函数（对账定时器会频繁走到这里） */
    remote_base = find_remote_payload(proc_handle, !want64);

    if (remote_base == NULL) {
        if (!payload_prepare(want64, dll_path, MAX_PATH, &payload_temp)) {
            jyb_log(L"payload_prepare", FALSE, GetLastError());
            return false;
        }
        wrote_file = true;

        /* 1) 把 DLL 路径写进目标进程 */
        path_bytes = (wcslen(dll_path) + 1) * sizeof(wchar_t);
        remote_path = VirtualAllocEx(proc_handle, NULL, path_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (remote_path == NULL) { jyb_log(L"VirtualAllocEx(path)", FALSE, GetLastError()); goto cleanup; }
        if (!WriteProcessMemory(proc_handle, remote_path, dll_path, path_bytes, NULL)) {
            jyb_log(L"WriteProcessMemory(path)", FALSE, GetLastError()); goto cleanup;
        }

        /* 2) 找到目标进程内 kernel32 的 LoadLibraryW 地址（跨架构要取对应位数的副本） */
        k32_base = (HMODULE)get_target_proc_dll_base(proc_handle, pid, L"kernel32.dll");
        if (k32_base == NULL) { jyb_log(L"get_target_proc_dll_base(kernel32)", FALSE, GetLastError()); goto cleanup; }
        jyb_log(L"get_target_proc_dll_base(kernel32)", TRUE, (DWORD)(ULONG_PTR)k32_base);

        /* 32 位宿主（32 位 Windows）自己就在 System32 的 32 位体系里；
           只有 64 位宿主处理 32 位目标时才去 SysWOW64 取 32 位 kernel32。 */
        loadlib_rva = export_rva_of_system_dll(
            (sizeof(void*) == 4)
                ? L"C:\\Windows\\System32\\kernel32.dll"
                : (target_is_wow64 ? L"C:\\Windows\\SysWOW64\\kernel32.dll"
                                   : L"C:\\Windows\\System32\\kernel32.dll"),
            "LoadLibraryW");
        if (loadlib_rva == 0) { jyb_log(L"export_rva_of_system_dll(LoadLibraryW)", FALSE, GetLastError()); goto cleanup; }

        /* 3) 远程 LoadLibraryW */
        thread = CreateRemoteThread(proc_handle, NULL, 0,
                                    (LPTHREAD_START_ROUTINE)((ULONG_PTR)k32_base + loadlib_rva),
                                    remote_path, 0, NULL);
        if (thread == NULL) { jyb_log(L"CreateRemoteThread(LoadLibraryW)", FALSE, GetLastError()); goto cleanup; }
        load_thread_started = true;
        {
            DWORD wait_ret = WaitForSingleObject(thread, 15000);
            load_thread_done = (wait_ret == WAIT_OBJECT_0);
            jyb_log(L"LoadLibraryW thread", load_thread_done,
                    (wait_ret == WAIT_TIMEOUT) ? ERROR_TIMEOUT : GetLastError());
        }
        CloseHandle(thread);
        if (!load_thread_done) {
            /* loader 线程还没退出：remote_path 和临时文件都不能释放/删除 */
            goto cleanup;
        }

        /* 4) 找到远端模块基址（不能用 GetExitCodeThread 取 HMODULE，64 位会被截断） */
        remote_base = find_remote_payload(proc_handle, !want64);
        if (remote_base == NULL) { jyb_log(L"find_remote_payload(load)", FALSE, GetLastError()); goto cleanup; }
    }

    /* 5) 导出表 RVA 从内嵌资源里读，和远端加载的是同一份二进制 */
    data = payload_bytes(want64, &data_size);
    if (data == NULL || data_size == 0) { jyb_log(L"payload_bytes", FALSE, GetLastError()); goto cleanup; }
    if (!pe_open(data, data_size, &v)) { jyb_log(L"pe_open", FALSE, 0); goto cleanup; }
    export_rva = pe_find_export(&v, "JybMaintain");
    if (export_rva == 0) { jyb_log(L"pe_find_export(JybMaintain)", FALSE, 0); goto cleanup; }

    /* 6) 参数结构体写进目标进程，调用 JybMaintain(args) */
    args.hwnd = (ULONGLONG)(ULONG_PTR)target_hwnd;
    args.affinity = affinity;
    args.owner_pid = GetCurrentProcessId();
    remote_args = VirtualAllocEx(proc_handle, NULL, sizeof(args), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote_args == NULL) { jyb_log(L"VirtualAllocEx(args)", FALSE, GetLastError()); goto cleanup; }
    if (!WriteProcessMemory(proc_handle, remote_args, &args, sizeof(args), NULL)) {
        jyb_log(L"WriteProcessMemory(args)", FALSE, GetLastError()); goto cleanup;
    }

    thread = CreateRemoteThread(proc_handle, NULL, 0,
                                (LPTHREAD_START_ROUTINE)((ULONG_PTR)remote_base + export_rva),
                                remote_args, 0, NULL);
    if (thread == NULL) { jyb_log(L"CreateRemoteThread(JybMaintain)", FALSE, GetLastError()); goto cleanup; }
    args_thread_started = true;
    {
        DWORD wait_ret = WaitForSingleObject(thread, 10000);
        DWORD exit_code = 0;
        args_thread_done = (wait_ret == WAIT_OBJECT_0);
        if (args_thread_done && GetExitCodeThread(thread, &exit_code)) {
            /* JybMaintain 成功返回 1；Win32 错误码（5/8/87 等）不是成功 */
            ok = (exit_code == 1);
            if (!ok && exit_code != 0) g_dll_last_err = exit_code;
        }
        else if (!args_thread_done) {
            g_dll_last_err = ERROR_TIMEOUT;
        }
        jyb_log(L"JybMaintain result", ok, exit_code);
        CloseHandle(thread);
    }

cleanup:
    /* 只有确认远端线程已退出，才能释放它正在读取的参数/路径内存。
       超时或 Wait 失败时宁可泄漏，也不能让目标进程访问已解除映射的页。 */
    if (remote_args != NULL && (!args_thread_started || args_thread_done)) {
        VirtualFreeEx(proc_handle, remote_args, 0, MEM_RELEASE);
    }
    if (remote_path != NULL && (!load_thread_started || load_thread_done)) {
        VirtualFreeEx(proc_handle, remote_path, 0, MEM_RELEASE);
    }
    /* 注入失败时清掉临时 DLL；稳定路径的文件留着复用。
       loader 未结束时不能删（它还在用这个路径）。 */
    if (!ok && wrote_file && payload_temp && remote_base == NULL &&
        (!load_thread_started || load_thread_done)) {
        DeleteFileW(dll_path);
    }
    if (!ok && out_err) {
        *out_err = g_dll_last_err != 0 ? g_dll_last_err : GetLastError();
        if (*out_err == 0) *out_err = 0xE0000003u;
    }
    return ok;
}
