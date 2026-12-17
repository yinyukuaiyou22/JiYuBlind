// telemetry_protocol.h —— 宿主与载荷之间唯一共享的日志线格式
//
// 为什么要单独一个头：payload 是注入到别人进程里的 DLL，不能把宿主的
// telemetry.h 拉进来（那里面有一堆 CRT/JSON/HTTP 依赖）。这里只放
// windows.h 和定长记录，两边按同一份布局读写。
//
// 布局约束：所有字段都是 DWORD，32/64 位下 sizeof 恒为 32 —— 载荷和宿主
// 不可能同时是同一架构（32 位宿主会向 64 位目标注入），一旦混入指针或
// size_t 就会读串位。改结构只能往末尾追加，且必须两边同时重新编译。
#pragma once

#include <windows.h>

/* 管道名：\\.\pipe\JiYuBlind.tel.<宿主 pid>
   载荷在 JYB_ARGS 里本来就能拿到 owner_pid，所以不需要改注入参数结构 */
#define JYB_TEL_PIPE_PREFIX L"\\\\.\\pipe\\JiYuBlind.tel."

#define JYB_TEL_REC_VERSION 1

/* 事件码。宿主负责映射成可读的 ev 名称；载荷只发数字，避免传字符串。 */
enum {
    JYB_TEL_START        = 1,  /* 载荷进入守护：a=affinity                    */
    JYB_TEL_MAINTAIN     = 2,  /* JybMaintain 结果：a=affinity b=ok(1/0) c=err */
    JYB_TEL_HOOK_OK      = 3,  /* WinEvent 钩子安装成功                        */
    JYB_TEL_HOOK_FAIL    = 4,  /* WinEvent 钩子安装失败：a=GetLastError        */
    JYB_TEL_SET_FAIL     = 5,  /* 守护补设失败：a=err b=失败数 c=成功数        */
    JYB_TEL_OWNER_GONE   = 6,  /* 宿主消失，载荷收手                          */
    JYB_TEL_SWEEP        = 7,  /* 兜底扫描一圈：a=本轮打开 a 过的窗口数        */
    JYB_TEL_STOP         = 8   /* 收到撤销请求，守护线程退出                   */
};

#pragma pack(push, 4)
typedef struct jyb_tel_rec {
    DWORD size;      /* sizeof(jyb_tel_rec)，用于版本/布局自检 */
    DWORD version;   /* JYB_TEL_REC_VERSION */
    DWORD tick;      /* 发送方的 GetTickCount，仅用于同一进程内排序 */
    DWORD pid;       /* 发送方进程 pid */
    DWORD code;      /* JYB_TEL_* */
    DWORD a;
    DWORD b;
    DWORD c;
} jyb_tel_rec;
#pragma pack(pop)

/* 编译期自检：布局一旦不是 32 字节，说明有人往结构里塞了非常量宽度类型 */
typedef char jyb_tel_rec_size_check[(sizeof(jyb_tel_rec) == 32) ? 1 : -1];
