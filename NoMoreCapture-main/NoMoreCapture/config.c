#include "lilith_is_all_you_need.h"
#include "telemetry.h"
#include "update.h"

// 保留旧版 INI 的标志位定义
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

    /* 向后兼容：新配置不存在但旧的 NoMoreCapture.ini 存在时，读写旧文件，避免偏好保存时丢失旧规则 */
    if (!file_exists(path)) {
        wchar_t legacy[MAX_PATH] = { 0 };
        get_legacy_config_path(legacy, MAX_PATH);
        if (file_exists(legacy)) {
            StringCchCopyW(path, MAX_PATH, legacy);
        }
    }
    StringCchCopyW(ctx->preferences_path, MAX_PATH, path);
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

    /* 上次成功应用的白名单映像名（以 | 分隔），仅保留记录，不自动恢复 */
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

    // Keep existing rules on disk. A read-only INI must never re-enable them.
    int old_mode = GetPrivateProfileIntW(L"Config", L"Mode", 0, path);
    ctx->show_pause_notice = (ctx->last_armed || ctx->last_global_mode ||
        ctx->guard.saved_exe_count || old_mode || !whitelist) &&
        !GetPrivateProfileIntW(L"Guard", L"PauseNoticeSeen", 0, path);
    ctx->last_armed = 0;
    ctx->auto_restore = 0;
    ctx->decoy.mode = 0;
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
    StringCchCopyW(ctx->committed_background_path, MAX_PATH, ctx->background_path);
    ctx->committed_scale_percent = ctx->scale_percent;
    ctx->committed_diag_interval_min = ctx->diag_interval_min;
    ctx->committed_autostart = ctx->autostart;
}

static void config_restore_committed(struct context* ctx) {
    StringCchCopyW(ctx->background_path, MAX_PATH, ctx->committed_background_path);
    ctx->scale_percent = ctx->committed_scale_percent;
    ctx->diag_interval_min = ctx->committed_diag_interval_min;
    ctx->autostart = ctx->committed_autostart;
}

// Only write editable preferences. Preserve legacy rules, credentials and unknown keys.
// The four keys are committed through a same-directory temp copy and an atomic
// replace, so a mid-save failure cannot leave a partially updated INI behind.
bool config_save_preferences(struct context* ctx) {
    wchar_t interval[16], scale[16];
    wchar_t tmp[MAX_PATH + 16];
    DWORD attrs;
    bool ok;
    if (ctx == NULL || ctx->preferences_path[0] == L'\0') return false;
    if (ctx->diag_interval_min != 0 &&
        (ctx->diag_interval_min < 5 || ctx->diag_interval_min > 1440)) return false;
    if (ctx->scale_percent < 5 || ctx->scale_percent > 1000) return false;
    if (ctx->autostart != 0 && ctx->autostart != 1) return false;
    if (wcslen(ctx->background_path) >= MAX_PATH) return false;

    const wchar_t* path = ctx->preferences_path;
    attrs = GetFileAttributesW(path);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        config_restore_committed(ctx);
        return false;
    }
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        config_restore_committed(ctx);
        return false;
    }

    StringCchPrintfW(tmp, ARRAYSIZE(tmp), L"%s.tmp", path);
    DeleteFileW(tmp);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (!CopyFileW(path, tmp, FALSE)) {
            config_restore_committed(ctx);
            return false;
        }
        SetFileAttributesW(tmp, FILE_ATTRIBUTE_NORMAL);
    }
    StringCchPrintfW(interval, ARRAYSIZE(interval), L"%d", ctx->diag_interval_min);
    StringCchPrintfW(scale, ARRAYSIZE(scale), L"%d", ctx->scale_percent);
    ok = WritePrivateProfileStringW(L"Config", L"AutoStart", ctx->autostart ? L"1" : L"0", tmp)
        && WritePrivateProfileStringW(L"Telemetry", L"DiagIntervalMin", interval, tmp)
        && WritePrivateProfileStringW(L"Config", L"Scale", scale, tmp)
        && WritePrivateProfileStringW(L"Config", L"Background", ctx->background_path, tmp);
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        config_restore_committed(ctx);
        return false;
    }
    StringCchCopyW(ctx->committed_background_path, MAX_PATH, ctx->background_path);
    ctx->committed_scale_percent = ctx->scale_percent;
    ctx->committed_diag_interval_min = ctx->diag_interval_min;
    ctx->committed_autostart = ctx->autostart;
    return true;
}

void config_save_guard_state(struct context* ctx) {
    if (ctx == NULL) return;
    wchar_t path[MAX_PATH] = { 0 };
    wchar_t num[32] = { 0 };
    wchar_t joined[8192] = { 0 };
    size_t pos = 0;
    if (ctx->preferences_path[0] != L'\0') {
        StringCchCopyW(path, MAX_PATH, ctx->preferences_path);
    }
    else {
        get_config_path(path, MAX_PATH);
    }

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
