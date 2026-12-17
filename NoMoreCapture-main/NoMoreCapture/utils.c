#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

enum {
    f_a = 0, // 捕获
    f_b = 1, // 是否是类名
    f_c = 2, // 是否是白名单模式
    f_d = 3, // 是否是透明模式
    f_e = 4, // 是否开启老板键
    f_f = 5, // 是否已经注册热键
    f_g = 6, // 是否开启保存
    f_h = 7
};

void clean_context(struct context* ptr_ctx) {
    if (ptr_ctx == NULL) {
        return;
    }
    /* 先等“应用”线程退出：它还会访问 ptr_ctx / guard / decoy。 */
    if (ptr_ctx->panel_ctx.apply_thread != NULL) {
        WaitForSingleObject(ptr_ctx->panel_ctx.apply_thread, 60000);
        CloseHandle(ptr_ctx->panel_ctx.apply_thread);
        ptr_ctx->panel_ctx.apply_thread = NULL;
    }
    if (ptr_ctx->win_hook) UnhookWinEvent(ptr_ctx->win_hook);
    WTSUnRegisterSessionNotification(ptr_ctx->window_hwnd);
    update_shutdown(ptr_ctx);
    diag_shutdown(ptr_ctx);
    safety_shutdown(ptr_ctx);
    /* 即使 guard worker 卡住没停下，也要先把老板键隐藏的窗口恢复出来。 */
    if (ptr_ctx->panel_ctx.is_boss_key_hidden) {
        int n = guard_count(ptr_ctx);
        for (int i = 0; i < n; i++) {
            HWND hwnd = guard_hwnd_at(ptr_ctx, i);
            if (hwnd != NULL && IsWindow(hwnd)) {
                ShowWindow(hwnd, SW_SHOW);
            }
        }
        ptr_ctx->panel_ctx.is_boss_key_hidden = false;
    }
    guard_shutdown(ptr_ctx);
    decoy_destroy(ptr_ctx);
    if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_h) == 1) {
        config_save(ptr_ctx); // 退出时保存配置
    }
    if (ptr_ctx->hdc) DeleteDC(ptr_ctx->hdc);
    if (ptr_ctx->bitmap) DeleteObject(ptr_ctx->bitmap);
    if (ptr_ctx->window_hwnd) DestroyWindow(ptr_ctx->window_hwnd);
    if (ptr_ctx->panel_ctx.pending_ico) DestroyIcon(ptr_ctx->panel_ctx.pending_ico);
    if (ptr_ctx->panel_ctx.using_ico) DestroyIcon(ptr_ctx->panel_ctx.using_ico);
    if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_f) == 1) {
        CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_f);
        UnregisterHotKey(ptr_ctx->window_hwnd, HOTKEY_ID);
    }
    Shell_NotifyIconW(NIM_DELETE, &ptr_ctx->tray_nid);
    notify_shutdown();
    /* 最后停诊断层：前面的恢复动作（撤销 WDA、恢复老板键窗口）也要留痕 */
    tel_shutdown();
    stbi_image_free(ptr_ctx->img_pixels);
}