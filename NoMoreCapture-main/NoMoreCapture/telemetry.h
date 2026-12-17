#pragma once

#include <windows.h>
#include <stdbool.h>

/* 远端上报模式：0 = 只写本地；1 = 只上传警告/错误与会话汇总；2 = 全量上传 */
#define JYB_TEL_MODE_OFF     0
#define JYB_TEL_MODE_ERRORS  1
#define JYB_TEL_MODE_ALL     2

#define TEL_LVL_INFO 1
#define TEL_LVL_WARN 2
#define TEL_LVL_ERR  3

/* 与 NoMoreCapture.rc / payload.rc 的版本资源保持一致 */
#define JYB_VERSION_STR "1.2.0"
#define JYB_VERSION_WSTR L"1.2.0"

/* 构建期可覆盖的默认上报端点：不写 ini 时用这里的值。
   在 vcxproj 的 PreprocessorDefinitions 里加
   JYB_TELEMETRY_DEFAULT_URL=L"https://logs.example.com/ingest"
   JYB_TELEMETRY_DEFAULT_KEY=L"your-write-only-key"
   即可把 VPS 地址打进 exe；ini 里的 [Telemetry] 仍然优先。 */
#ifndef JYB_TELEMETRY_DEFAULT_URL
#define JYB_TELEMETRY_DEFAULT_URL L""
#endif
#ifndef JYB_TELEMETRY_DEFAULT_KEY
#define JYB_TELEMETRY_DEFAULT_KEY L""
#endif

/* 启动/停止。url 为空或 mode=0 时只保留本地日志，不产生任何网络请求。 */
bool tel_init(const wchar_t* url, const wchar_t* key, int mode);
void tel_shutdown(void);

/* 语义化埋点：ev 是稳定的事件名（不要放可变文本），msg 放简短细节。
   a/b/c 是三个数值槽，按事件约定填写；只允许 ASCII 事件名。 */
void tel_event(int level, const char* ev, const char* img, const char* msg,
               long a, long b, long c);

/* 记录 pid -> 映像名，供注入结果与载荷上报补全 img 字段。
   只做一次快照，进程退出后条目仍保留（历史事件仍可读）。 */
void tel_note_process(DWORD pid);

/* 取已知 pid 的映像名（UTF-8，失败时 out 为空串）。 */
void tel_img_of(DWORD pid, char* out, int cap);

/* 托盘菜单：导出诊断包 / 打开日志目录 */
void tel_export_bundle(HWND owner);
void tel_open_log_dir(void);

/* 供 update/diag 模块读取当前会话信息（返回内部静态缓冲区，勿释放） */
const wchar_t* tel_get_log_dir(void);
const wchar_t* tel_get_url(void);
const wchar_t* tel_get_key(void);
const char* tel_get_sid(void);
const char* tel_get_osver(void);
int tel_get_mode(void);
void tel_wake_writer(void);
