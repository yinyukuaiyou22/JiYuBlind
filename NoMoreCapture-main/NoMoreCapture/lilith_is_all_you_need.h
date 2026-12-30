#pragma once


#include <Windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdbool.h>
#include <strsafe.h>
#include <windowsx.h>
#include <stdint.h>
#include <intsafe.h>
#include <intrin.h>
#include "stb_image.h"
#include "stb_image_resize2.h"
#include <psapi.h>
#include "resource.h"
#include <commctrl.h>
#include <wtsapi32.h>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "psapi.lib")

#define WM_TRAYICON (WM_USER + 1)

#define WM_GUARD_TICK      (WM_USER + 101)
#define WM_JYB_NOTIFY      (WM_USER + 102)
#define WM_JYB_STATUS      (WM_USER + 103)
#define WM_JYB_PANEL_UPDATE (WM_USER + 104)

enum {
    threshold = 3
};

enum {
    size_str = 128
};

enum {
    HOTKEY_ID = 1145
};

#include "lilith_is_all_you_need.h"

struct panel_context {
    HWND panel_hwnd;
    HWND target_window_hwnd;
    WNDPROC prev_picture_box_proc;
    HICON pending_ico;
    HICON using_ico;
    HCURSOR normal_cur;
    HCURSOR using_cur;

    struct hotkey{
        WORD hotkey;
        BYTE virtual_code;
        BYTE modifiers;
        UINT mod_reg;
    };
    bool is_boss_key_hidden;
    int bitwise;
    HANDLE apply_thread;          /* 最近一次“应用”后台线程；退出时 join，避免 ctx 提前释放 */
};

struct inject_context {
    DWORD x86_rva;
    uintptr_t x64_rva;
};

/* 替身画面上下文：每个受保护窗口在正下方贴一张同尺寸切片，不占桌面，详见 decoy.c 顶部注释 */
#define DECOY_MAX_SLOTS 32

struct decoy_slot {
    HWND target;      /* 受保护窗口 */
    HWND decoy;       /* 贴它正下方的替身窗口 */
    RECT rect;        /* 上次同步时的窗口矩形 */
};

struct decoy_ctx {
    HBITMAP src_bmp;  /* 全屏预备图（替身的素材来源） */
    HDC     src_dc;
    void*   src_bits;
    int     src_x, src_y, src_w, src_h;
    bool    src_ready;

    struct decoy_slot slots[DECOY_MAX_SLOTS];
    int     slot_count;

    wchar_t image_path[MAX_PATH];
    int mode;              /* 0 = 原版（穿透/黑块由 f_d 决定），1 = 替身画面 */
    bool active;
    bool ready;
    DWORD last_park;
    UINT_PTR timer;    /* 主线程对账定时器 */
};


/* ---- 亲和性对账模块（guard.c）：多窗口保护名单，见 guard.h 顶部注释 ---- */
#define GUARD_MAX_ENTRIES 128
#define GUARD_MAX_PIDS     128

struct guard_entry {
    HWND    hwnd;             /* 最近一次绑定到的窗口（可能已销毁） */
    DWORD   pid;              /* 绑定时所属进程 */
    wchar_t exe[MAX_PATH];    /* 进程映像名：进程重启/窗口重建后据此重绑 */
};

struct guard_pid_state {
    DWORD pid;
    HWND  hwnd;               /* 用来触发注入的代表窗口 */
    DWORD want;               /* 期望的亲和性 */
    DWORD last_ok;            /* 上一次下发成功的 tick */
    DWORD last_try;
    DWORD last_err;           /* 最近一次失败的错误码（8=分层窗口 WDA 失败） */
    DWORD generation;         /* 入队时的停止代数；停止后迟到的结果无效 */
    DWORD job_seq;            /* 队列内作业序号；被更新作业覆盖后旧结果无效 */
    bool  ok;
    volatile LONG pending;
};

struct guard_scope_ctx {
    int kind;                 /* 当前 active 的全屏范围异常 */
    bool active;
    HWND candidate_hwnd;
    HWND source_hwnd;
    DWORD event_id;           /* 每次新异常递增；同一异常持续期间不变 */
    bool has_closed;          /* 名单窗口关闭后等待用户核对 */
    HWND closed_hwnd;
    wchar_t closed_exe[MAX_PATH];
    DWORD closed_tick;
};

struct guard_ctx {
    /* 当前受保护目标名单（按 HWND 精确记账，可同时保护多个窗口） */
    struct guard_entry entries[GUARD_MAX_ENTRIES];
    int  count;

    /* 上次成功应用的保护范围：仅保留记录，不再自动恢复 */
    wchar_t saved_exes[GUARD_MAX_ENTRIES][MAX_PATH];
    int saved_exe_count;

    struct guard_pid_state pids[GUARD_MAX_PIDS];

    bool armed;               /* 用户点过"应用"之后为 true */
    DWORD generation;         /* 停止全部/重新开始时递增，用于作废迟到结果 */
    DWORD job_counter;        /* 自增作业序号 */
    struct guard_scope_ctx scope;
    volatile LONG dirty;      /* WinEvent 合并标记 */
    volatile LONG busy;       /* worker 正在执行一批注入 */
    volatile LONG stop;
    DWORD last_force;         /* 上一次全量重发的 tick */
    volatile LONG last_tick;  /* guard_tick 最近一次执行的 tick（看门狗用） */

    UINT_PTR timer;
    HANDLE   worker;
    HANDLE   wake;
    HANDLE   idle;
    CRITICAL_SECTION lock;
};

struct safety_ctx {
    HANDLE single_mutex;
    HANDLE watchdog_thread;
    HANDLE watchdog_stop;
    volatile LONG stop;
    int sleep_blocked;
};

struct context {
    HINSTANCE instance;
    struct basic_info { // 嵌套是非标准写法 但是就这样吧
        wchar_t class_name[size_str];
        wchar_t window_name[size_str];
        WNDPROC proc_func;
        int window_x;
        int window_y;
        int window_width;
        int window_height;
    };
    struct window_ctx {
        HWND window_hwnd;
    };
    struct paint_ctx {
        HBITMAP bitmap;
        HDC hdc;
        void* bits;
    };
    struct img_ctx {
        unsigned char* img_pixels;
        int img_x;
        int img_y;
        int cnt_channels;
    };
    struct cfg_ctx {
        wchar_t background_path[MAX_PATH];  // 自定义背景图路径，空串表示使用内置背景
        int scale_percent;                  // 背景缩放百分比，100 = 原始大小
        wchar_t telemetry_url[512];         // 诊断日志上报地址；空 = 只写本地
        wchar_t telemetry_key[128];         // 上报鉴权头 X-JYB-Key
        int telemetry_mode;                 // 0=只本地 1=只传告警/错误 2=全量

        int autostart;                      // 开机自启（HKCU Run）
        int prevent_sleep;                  // 保护开启时阻止空闲睡眠/息屏
        int auto_restore;                   // 启动/更新后恢复上次保护范围
        wchar_t preferences_path[MAX_PATH];
        bool show_pause_notice;
        int last_armed;
        int last_global_mode;               // 上次是否为全局模式

        wchar_t update_url[512];            // 更新服务 base；空则从 telemetry_url 推导
        wchar_t update_key[128];            // X-JYB-Update-Key
        wchar_t update_channel[32];         // 更新通道，默认 friends
        int update_enabled;                 // 1=启用后台检查/下载
        int update_check_interval_min;      // 检查周期（分钟）

        int diag_interval_min;              // 自动诊断包上传间隔（分钟，0=关闭）

        /* 最近一次成功持久化或加载的偏好值：保存/重建失败时用于回退 */
        wchar_t committed_background_path[MAX_PATH];
        int committed_scale_percent;
        int committed_diag_interval_min;
        int committed_autostart;
    };
    struct misc_ctx {
        POINT pt_mouse_down;
        bool is_mouse_down;
    };
    struct tray_ctx {
        NOTIFYICONDATA tray_nid;
    };
    struct panel_context panel_ctx;
    struct inject_context inject_ctx;
    struct decoy_ctx decoy;
    HWINEVENTHOOK win_hook;
    struct guard_ctx guard;
    struct safety_ctx safety;
};



LRESULT CALLBACK lilith_wndproc(
    HWND hwnd,
    UINT msg,
    WPARAM wparam,
    LPARAM lparam
);

INT_PTR CALLBACK dlg_proc(HWND hwnd, UINT umsg, WPARAM wparam, LPARAM lparam);

enum {
    err = 0,
    info = 1,
    warn = 2
};

#define LILITH_DEBUG
#ifdef LILITH_DEBUG
void out(const wchar_t* str, int opt);
#else
#define out(str, opt) ((void)0)
#endif // LILITH_DEBUG

void load_ctx_basic(struct context* ptr_ctx);
void class_init(WNDCLASSEXW* ptr_class, struct context* ptr_ctx);
bool init_bmi(struct context* ptr_ctx);
bool init_img_ctx(struct context* ptr_ctx);
void clean_context(struct context* ptr_ctx);
bool add_tray_icon(struct context* ptr_ctx);
bool init_panel(struct context* ptr_ctx);

// 背景图 / 缩放 / 配置 / 预览
void draw_png_with_premulitply_alpha(struct context* ptr_ctx);
bool load_background_image(struct context* ptr_ctx);
bool rebuild_background(struct context* ptr_ctx);
void show_preview_window(const wchar_t* background_path, int scale_percent);
void config_load(struct context* ptr_ctx);
bool config_save_preferences(struct context* ctx);
void config_save_guard_state(struct context* ptr_ctx);

//DLGPROC dlg_proc; // 回调函数

#define CHECK_BIT(var, bit_pos)  (((var) >> (bit_pos)) & 1U)
#define SET_BIT(var, bit_pos)    ((var) |= (1U << (bit_pos)))
#define CLEAR_BIT(var, bit_pos)  ((var) &= ~(1U << (bit_pos)))
#define TOGGLE_BIT(var, bit_pos) ((var) ^= (1U << (bit_pos)))

struct context* g_ptr_ctx;

void remove_anti_capture(HWND hwnd, struct context* ptr_ctx);
BOOL CALLBACK enum_windows_proc_remove(HWND hwnd, LPARAM lparam);

void CALLBACK WinEventProc(HWINEVENTHOOK hWinEventHook, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);

bool init_inject_ctx(struct inject_context* ptr_ctx);

/* 注入（worker 线程调用；同步阻塞）。out_err 可为 NULL，失败时返回最后错误码 */
bool do_inject_anti_capture(DWORD pid, HWND target_hwnd, DWORD affinity, struct inject_context* ptr_inject_ctx, DWORD* out_err);
bool is_unsafe_process_pid(DWORD pid);

/* DLL 注入路径（主路径）；失败时上层回退到 shellcode。out_err 返回失败步骤的错误码 */
bool inject_via_dll(HANDLE proc_handle, DWORD pid, HWND target_hwnd, DWORD affinity, bool target_is_wow64, DWORD* out_err);

#define WM_INJECT_FINISHED (WM_USER + 100)

struct inject_task {
    struct context* main_ctx;          // 主上下文
    HWND hwnd_to_remove[256];          // 需要移除注入的窗口
    int remove_count;
    HWND hwnd_to_add[256];             // 需要添加注入的窗口
    int add_count;
    bool is_global_mode;               // 是否是全局模式
    bool remove_global;
};