#include "lilith_is_all_you_need.h"
#include "decoy.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

inline void dbg_ulw(struct context* ptr_ctx) {
    if (ptr_ctx == NULL || ptr_ctx->bits == NULL) {
        return;
    }
    BYTE* ptr_bits = ptr_ctx->bits;
    for (int i = 0; i < ptr_ctx->window_height * ptr_ctx->window_width; i++) {
        //内存布局 B:xxxx(4words)G:xxxx(4words)R:xxxx(4words)A:xxxxx(4words)B:xxxx(4words)G:xxxx(4words)R:xxxx(4words)A:xxxxx(4words)...
        ptr_bits[i * 4 + 0] = 0; // B
        ptr_bits[i * 4 + 1] = 0; // G
        ptr_bits[i * 4 + 2] = 255; // R
        ptr_bits[i * 4 + 3] = 128; // A
        // i 实际上是控制第几组(B,G,R,A)
    }
}

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
                     _In_opt_ HINSTANCE hPrevInstance,
                     _In_ LPWSTR    lpCmdLine,
                     _In_ int       nCmdShow)
{
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nCmdShow);

    /* 更新助手模式必须在任何 UI/配置/互斥量之前处理 */
    {
        int urc = update_try_command_line();
        if (urc >= 0) {
            return urc;
        }
    }

    struct context ctx = { 0 };
    ctx.instance = hInstance; // 装入instance
    /* 先占单实例互斥量：已有实例在跑时，重复启动不能触发 pending 替换 */
    if (!safety_acquire_single_instance(&ctx)) {
        return 0;
    }

    /* 已下载的新版本：在启动最早阶段拉起助手完成替换，当前旧进程退出 */
    if (update_apply_pending_early()) {
        return 0;
    }

    // 注册热键等通用控件类（必须在使用 msctls_hotkey32 控件之前调用，否则老板键热键控件无法创建）
    INITCOMMONCONTROLSEX icex;
    icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
    icex.dwICC = ICC_HOTKEY_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icex);

    bool ret = false;
    BOOL win_ret = 0;
    config_load(&ctx);
    /* 尽早启动诊断层：后面任何一步失败都能留下记录（本地日志始终开启） */
    tel_init(ctx.telemetry_url, ctx.telemetry_key, ctx.telemetry_mode);
    update_after_tel_init(&ctx);
    init_img_ctx(&ctx);
    load_ctx_basic(&ctx);
    WNDCLASSEXW wnd_class = { 0 };
    class_init(&wnd_class,&ctx);
    if (RegisterClassExW(&wnd_class) == 0) {
        //失败了
        out(L"注册窗口类失败", err);
        return -1;
    }

    //SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    DWORD ext_style = WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    DWORD style = WS_POPUP;
    ctx.window_hwnd = CreateWindowExW(ext_style, ctx.class_name, ctx.window_name, style, ctx.window_x, ctx.window_y, ctx.window_width, ctx.window_height, NULL, NULL, ctx.instance, &ctx);
    if (ctx.window_hwnd == NULL) {
        out(L"创建窗口失败", err);
        return -1;
    }

    /* 会话切换（锁屏/解锁、远程连接上/下）时叫醒对账：远控场景最容易在这一刻掉保护 */
    WTSRegisterSessionNotification(ctx.window_hwnd, NOTIFY_FOR_THIS_SESSION);

    if (init_panel(&ctx) == false) {
        out(L"创建Control Panel失败", err);
        return -1;
    }

    if (init_bmi(&ctx) == false) {
        out(L"初始化DIBSection失败", err);
        return -1;
    }

    if (add_tray_icon(&ctx) == false) {
        out(L"初始化托盘图标失败", err);
        return -1;
    }
    notify_init(&ctx);

    // trick:SetWindowDisplay内部实现会检查有没有LAYERED 这样绕过去 且时机可能很重要
    LONG_PTR curr_ex_style = GetWindowLongPtr(ctx.window_hwnd, GWL_EXSTYLE);
    SetWindowLongPtr(ctx.window_hwnd, GWL_EXSTYLE, curr_ex_style & ~WS_EX_LAYERED);
    SetWindowDisplayAffinity(ctx.window_hwnd, WDA_EXCLUDEFROMCAPTURE);
    SetWindowLongPtr(ctx.window_hwnd, GWL_EXSTYLE, curr_ex_style); 

    if (ctx.panel_ctx.panel_hwnd != NULL) {
        SetWindowDisplayAffinity(ctx.panel_ctx.panel_hwnd, WDA_EXCLUDEFROMCAPTURE);
    }
    
    if (init_inject_ctx(&ctx.inject_ctx) == false) {
        out(L"初始化注入器失败", err);
        return -1;
    }

    g_ptr_ctx = &ctx;

    /* 亲和性对账（兜底保险）：所有阻塞注入都在它的 worker 线程里，
       主线程只做枚举和记账，WinEvent 钩子不再直接注入 */
    if (!guard_init(&ctx)) {
        out(L"初始化对账线程失败", err);
    }

    /* 自检用：JYB_TEST_HWND=<十进制窗口句柄> 时，把该窗口所属进程当成"白名单里的一项"
       并直接开启对账，便于在没有 UI 交互的情况下验证整条链路（注入 + 守护 + 重绑） */
    {
        wchar_t buf[64] = { 0 };
        bool used_test = false;
        if (GetEnvironmentVariableW(L"JYB_TEST_HWND", buf, 64) > 0) {
            HWND probe_hwnd = (HWND)(ULONG_PTR)_wcstoui64(buf, NULL, 10);
            if (probe_hwnd != NULL && IsWindow(probe_hwnd)) {
                guard_add_entry(&ctx, probe_hwnd);
                guard_arm(&ctx, true);
                guard_flush(&ctx, 15000);
                used_test = true;
            }
        }
        if (!used_test) {
            guard_restore_saved(&ctx);
        }
    } // 为了给钩子

    // 替身画面模块：放在 guard_init/恢复之后，Mode=1 时 decoy 读取 guard 白名单才安全
    if (decoy_init(&ctx)) {
        if (ctx.decoy.mode == 1) {
            decoy_enable(&ctx, true);
        }
    }

    // 注册 WinEvent 钩子：全局模式下自动保护之后新创建/显示的窗口
    ctx.win_hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, NULL, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    ctx.hdc = CreateCompatibleDC(NULL);
    SelectObject(ctx.hdc, ctx.bitmap);
    POINT window_pt = { ctx.window_x,ctx.window_y };
    POINT start_pt = { 0,0 };
    SIZE window_size = { ctx.window_width,ctx.window_height };
    BLENDFUNCTION blend_opt = { 0 };
    draw_png_with_premulitply_alpha(&ctx);
    blend_opt.AlphaFormat = AC_SRC_ALPHA;
    blend_opt.SourceConstantAlpha = 255;
    blend_opt.BlendOp = AC_SRC_OVER;
    if (UpdateLayeredWindow(ctx.window_hwnd, NULL, &window_pt, &window_size,ctx.hdc, &start_pt, 0, &blend_opt, ULW_ALPHA) == 0){
        out(L"初次ULW失败", err);
        return -1;
    }
    ShowWindow(ctx.window_hwnd, SW_SHOW);

    safety_init(&ctx);
    update_init(&ctx);
    diag_init(&ctx);
    update_ui_ready(&ctx);
    notify_refresh_status(&ctx);
    
    //消息循环
    MSG curr_msg;
    while (GetMessage(&curr_msg, NULL, 0, 0) > 0) {
        if (ctx.panel_ctx.panel_hwnd == NULL || !IsDialogMessage(ctx.panel_ctx.panel_hwnd, &curr_msg)) { // 优先让非模态对话框处理
            TranslateMessage(&curr_msg);
            DispatchMessageW(&curr_msg);
        }
    }
    clean_context(&ctx);
    return 0;
}