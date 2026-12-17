#include "lilith_is_all_you_need.h"
#include "telemetry.h"
#include "update.h"

// 与 control_panel.c 中的 bitwise 标志位保持一致
enum {
    cfg_f_c = 2, // 白名单模式
    cfg_f_d = 3, // 穿透模式
    cfg_f_e = 4  // 老板键
};

static void get_config_path_named(wchar_t* buf, size_t n, const wchar_t* file_name) {
    wchar_t exe_path[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    wchar_t* slash = wcsrchr(exe_path, L'\\');
    if (slash != NULL) {
        *(slash + 1) = L'\0';
    }
    StringCchPrintfW(buf, n, L"%s%s", exe_path, file_name);
}

static void get_config_path(wchar_t* buf, size_t n) {
    get_config_path_named(buf, n, L"JiYuBlind.ini");
}

static void get_legacy_config_path(wchar_t* buf, size_t n) {
    get_config_path_named(buf, n, L"NoMoreCapture.ini");
}

static bool file_exists(const wchar_t* p) {
    DWORD attr = GetFileAttributesW(p);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void config_load(struct context* ctx) {
    if (ctx == NULL) {
        return;
    }
    wchar_t path[MAX_PATH] = { 0 };
    get_config_path(path, MAX_PATH);

    /* 向后兼容：新配置不存在但旧的 NoMoreCapture.ini 存在时，读旧文件（保存仍写新名字） */
    if (!file_exists(path)) {
        wchar_t legacy[MAX_PATH] = { 0 };
        get_legacy_config_path(legacy, MAX_PATH);
        if (file_exists(legacy)) {
            StringCchCopyW(path, MAX_PATH, legacy);
        }
    }
    int whitelist = GetPrivateProfileIntW(L"Config", L"WhiteList", 1, path);
    int transparent = GetPrivateProfileIntW(L"Config", L"Transparent", 1, path);
    int bosskey = GetPrivateProfileIntW(L"Config", L"BossKey", 0, path);
    int hotkey_vk = GetPrivateProfileIntW(L"Config", L"HotKeyVk", 0, path);
    int hotkey_mods = GetPrivateProfileIntW(L"Config", L"HotKeyMods", 0, path);
    ctx->scale_percent = GetPrivateProfileIntW(L"Config", L"Scale", 100, path);
    GetPrivateProfileStringW(L"Config", L"Background", L"", ctx->background_path, MAX_PATH, path);

    /* 诊断上报：默认只传告警/错误；端点为空时等于关闭远端，本地日志照常保留 */
    GetPrivateProfileStringW(L"Telemetry", L"Url", JYB_TELEMETRY_DEFAULT_URL,
                             ctx->telemetry_url, 512, path);
    GetPrivateProfileStringW(L"Telemetry", L"Key", JYB_TELEMETRY_DEFAULT_KEY,
                             ctx->telemetry_key, 128, path);
    ctx->telemetry_mode = GetPrivateProfileIntW(L"Telemetry", L"Mode", 1, path);
    if (ctx->telemetry_mode < 0) ctx->telemetry_mode = 0;
    if (ctx->telemetry_mode > 2) ctx->telemetry_mode = 2;

    ctx->diag_interval_min = GetPrivateProfileIntW(L"Telemetry", L"DiagIntervalMin", 120, path);
    if (ctx->diag_interval_min < 0) ctx->diag_interval_min = 0;
    if (ctx->diag_interval_min > 0 && ctx->diag_interval_min < 5) ctx->diag_interval_min = 5;
    if (ctx->diag_interval_min > 1440) ctx->diag_interval_min = 1440;

    ctx->autostart = GetPrivateProfileIntW(L"Config", L"AutoStart", 1, path) ? 1 : 0;
    ctx->prevent_sleep = GetPrivateProfileIntW(L"Guard", L"PreventSleep", 1, path) ? 1 : 0;
    ctx->auto_restore = GetPrivateProfileIntW(L"Guard", L"AutoRestore", 1, path) ? 1 : 0;
    ctx->last_armed = GetPrivateProfileIntW(L"Guard", L"LastArmed", 0, path) ? 1 : 0;
    ctx->last_global_mode = GetPrivateProfileIntW(L"Guard", L"GlobalMode", 0, path) ? 1 : 0;

    GetPrivateProfileStringW(L"Update", L"Url", JYB_UPDATE_DEFAULT_URL,
                             ctx->update_url, 512, path);
    GetPrivateProfileStringW(L"Update", L"Key", JYB_UPDATE_DEFAULT_KEY,
                             ctx->update_key, 128, path);
    GetPrivateProfileStringW(L"Update", L"Channel", L"friends",
                             ctx->update_channel, 32, path);
    ctx->update_enabled = GetPrivateProfileIntW(L"Update", L"Enabled", 1, path) ? 1 : 0;
    ctx->update_check_interval_min = GetPrivateProfileIntW(L"Update", L"CheckIntervalMin", 360, path);
    if (ctx->update_check_interval_min < 60) ctx->update_check_interval_min = 60;
    if (ctx->update_check_interval_min > 1440) ctx->update_check_interval_min = 1440;

    /* 上次成功应用的白名单映像名（以 | 分隔），供重启/热更新后自动恢复 */
    {
        wchar_t saved[8192] = { 0 };
        GetPrivateProfileStringW(L"Guard", L"WhiteListExe", L"", saved,
                                 (DWORD)(sizeof(saved) / sizeof(saved[0])), path);
        ctx->guard.saved_exe_count = 0;
        wchar_t* p = saved;
        while (*p != L'\0' && ctx->guard.saved_exe_count < GUARD_MAX_ENTRIES) {
            wchar_t* sep = wcschr(p, L'|');
            size_t len = sep != NULL ? (size_t)(sep - p) : wcslen(p);
            if (len > 0 && len < MAX_PATH) {
                memcpy(ctx->guard.saved_exes[ctx->guard.saved_exe_count], p, len * sizeof(wchar_t));
                ctx->guard.saved_exes[ctx->guard.saved_exe_count][len] = L'\0';
                ctx->guard.saved_exe_count++;
            }
            if (sep == NULL) break;
            p = sep + 1;
        }
    }

    /* 替身画面：Mode 0=原版行为（向后兼容） 1=替身画面；DecoyImage 为空则用桌面快照 */
    ctx->decoy.mode = GetPrivateProfileIntW(L"Config", L"Mode", 0, path);
    GetPrivateProfileStringW(L"Config", L"DecoyImage", L"", ctx->decoy.image_path, MAX_PATH, path);

    if (whitelist) {
        SET_BIT(ctx->panel_ctx.bitwise, cfg_f_c);
    }
    else {
        CLEAR_BIT(ctx->panel_ctx.bitwise, cfg_f_c);
    }
    if (transparent) {
        SET_BIT(ctx->panel_ctx.bitwise, cfg_f_d);
    }
    else {
        CLEAR_BIT(ctx->panel_ctx.bitwise, cfg_f_d);
    }
    if (bosskey) {
        SET_BIT(ctx->panel_ctx.bitwise, cfg_f_e);
    }
    else {
        CLEAR_BIT(ctx->panel_ctx.bitwise, cfg_f_e);
    }

    ctx->panel_ctx.virtual_code = (BYTE)(hotkey_vk & 0xFF);
    ctx->panel_ctx.modifiers = (BYTE)(hotkey_mods & 0xFF);
    ctx->panel_ctx.hotkey = (WORD)(hotkey_vk | (hotkey_mods << 8));

    if (ctx->scale_percent < 5 || ctx->scale_percent > 1000) {
        ctx->scale_percent = 100;
    }
}

void config_save(struct context* ctx) {
    if (ctx == NULL) {
        return;
    }
    wchar_t path[MAX_PATH] = { 0 };
    get_config_path(path, MAX_PATH);

    wchar_t num[32] = { 0 };

    StringCchPrintfW(num, 32, L"%d", CHECK_BIT(ctx->panel_ctx.bitwise, cfg_f_c) ? 1 : 0);
    WritePrivateProfileStringW(L"Config", L"WhiteList", num, path);

    StringCchPrintfW(num, 32, L"%d", CHECK_BIT(ctx->panel_ctx.bitwise, cfg_f_d) ? 1 : 0);
    WritePrivateProfileStringW(L"Config", L"Transparent", num, path);

    StringCchPrintfW(num, 32, L"%d", CHECK_BIT(ctx->panel_ctx.bitwise, cfg_f_e) ? 1 : 0);
    WritePrivateProfileStringW(L"Config", L"BossKey", num, path);

    StringCchPrintfW(num, 32, L"%d", (int)ctx->panel_ctx.virtual_code);
    WritePrivateProfileStringW(L"Config", L"HotKeyVk", num, path);

    StringCchPrintfW(num, 32, L"%d", (int)ctx->panel_ctx.modifiers);
    WritePrivateProfileStringW(L"Config", L"HotKeyMods", num, path);

    StringCchPrintfW(num, 32, L"%d", ctx->scale_percent);
    WritePrivateProfileStringW(L"Config", L"Scale", num, path);

    WritePrivateProfileStringW(L"Config", L"Background", ctx->background_path, path);

    StringCchPrintfW(num, 32, L"%d", ctx->decoy.mode);
    WritePrivateProfileStringW(L"Config", L"Mode", num, path);
    WritePrivateProfileStringW(L"Config", L"DecoyImage", ctx->decoy.image_path, path);

    WritePrivateProfileStringW(L"Telemetry", L"Url", ctx->telemetry_url, path);
    WritePrivateProfileStringW(L"Telemetry", L"Key", ctx->telemetry_key, path);
    StringCchPrintfW(num, 32, L"%d", ctx->telemetry_mode);
    WritePrivateProfileStringW(L"Telemetry", L"Mode", num, path);
    StringCchPrintfW(num, 32, L"%d", ctx->diag_interval_min);
    WritePrivateProfileStringW(L"Telemetry", L"DiagIntervalMin", num, path);

    StringCchPrintfW(num, 32, L"%d", ctx->autostart ? 1 : 0);
    WritePrivateProfileStringW(L"Config", L"AutoStart", num, path);

    StringCchPrintfW(num, 32, L"%d", ctx->prevent_sleep ? 1 : 0);
    WritePrivateProfileStringW(L"Guard", L"PreventSleep", num, path);
    StringCchPrintfW(num, 32, L"%d", ctx->auto_restore ? 1 : 0);
    WritePrivateProfileStringW(L"Guard", L"AutoRestore", num, path);

    WritePrivateProfileStringW(L"Update", L"Url", ctx->update_url, path);
    WritePrivateProfileStringW(L"Update", L"Key", ctx->update_key, path);
    WritePrivateProfileStringW(L"Update", L"Channel", ctx->update_channel, path);
    StringCchPrintfW(num, 32, L"%d", ctx->update_enabled ? 1 : 0);
    WritePrivateProfileStringW(L"Update", L"Enabled", num, path);
    StringCchPrintfW(num, 32, L"%d", ctx->update_check_interval_min);
    WritePrivateProfileStringW(L"Update", L"CheckIntervalMin", num, path);
}

void config_save_guard_state(struct context* ctx) {
    if (ctx == NULL) return;
    wchar_t path[MAX_PATH] = { 0 };
    wchar_t num[32] = { 0 };
    wchar_t joined[8192] = { 0 };
    size_t pos = 0;
    get_config_path(path, MAX_PATH);

    StringCchPrintfW(num, 32, L"%d", ctx->guard.armed ? 1 : 0);
    WritePrivateProfileStringW(L"Guard", L"LastArmed", num, path);
    StringCchPrintfW(num, 32, L"%d", CHECK_BIT(ctx->panel_ctx.bitwise, cfg_f_c) == 0 ? 1 : 0);
    WritePrivateProfileStringW(L"Guard", L"GlobalMode", num, path);

    EnterCriticalSection(&ctx->guard.lock);
    for (int i = 0; i < ctx->guard.saved_exe_count && i < GUARD_MAX_ENTRIES; i++) {
        const wchar_t* name = ctx->guard.saved_exes[i];
        size_t len = wcslen(name);
        if (len == 0) continue;
        if (pos + len + 2 >= sizeof(joined) / sizeof(joined[0])) break;
        if (pos > 0) joined[pos++] = L'|';
        memcpy(joined + pos, name, len * sizeof(wchar_t));
        pos += len;
        joined[pos] = L'\0';
    }
    LeaveCriticalSection(&ctx->guard.lock);
    WritePrivateProfileStringW(L"Guard", L"WhiteListExe", joined, path);
}
