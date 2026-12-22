# Changelog

本项目的所有重要变更都会记录在此文件中。

格式基于 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号遵循 [Semantic Versioning](https://semver.org/lang/zh-CN/)。

## [1.2.3] - 2026-12-22

### 修复

- **恢复多窗口并行保护**：1.2.2 把保护名单限制为单个窗口，再次应用会替换前一个窗口。现在在列表中选中窗口点击“应用”会加入保护名单，可继续添加其他窗口并行保护；选中已保护窗口再次点击“取消保护”只移除该窗口；托盘/悬浮窗“停止保护”才停止全部；目标窗口关闭时只移除失效窗口并提示剩余保护数量。
- **多目标对账与载荷**：`guard.c` 按 HWND 维护保护名单和每个目标的下发槽位，同进程多个窗口互不覆盖；`payload.c` 维护最多 128 个目标的守护名单，按目标逐个设置/还原，宿主退出或消失时还原全部目标；状态查询分别统计总目标、成功、失败与待确认数量。
- **面板/托盘提示**：状态文本与托盘提示显示保护窗口数量，范围提示改为“加入保护/可继续添加其他窗口并行保护”，帮助文本同步；退出确认在多窗口时显示保护数量。
- **测试**：新增多窗口 payload/guard/UI 回归用例，更新状态测试夹具与会话计数。

## [1.2.2] - 2026-12-22

### 改动

- **单窗口保护**：控制面板改为从窗口列表中选择并保护唯一的目标 HWND，不再连带同进程其它窗口；列表仅在本机区分重名窗口（应用名/位置/列表编号），选择/应用/取消/停止状态分离，处理中可取消、失败可重试、失效选择自动清理并保持焦点；托盘/悬浮窗菜单新增“停止保护”，目标窗口关闭后自动停止并提示。
- **旧规则暂停**：旧的全局/白名单/替身画面/老板键规则不再自动执行或启动时恢复，磁盘上原有配置保留；首次打开面板会提示“旧规则已暂停，其他设置已保留”。
- **偏好与保险**：偏好设置只原子保存四项可编辑偏好（开机自启、诊断间隔、缩放、背景），写入失败回滚已提交值；开机自启失败单独提示；保留单实例、防睡眠、电源/会话变化后的单窗口重设与退出确认。
- **诊断包隐私收紧**：上传前按白名单重建字段（`t/sid/ver/os/arch/comp/ev/img` 与整数槽），默认排除 `msg`、路径、窗口标题、令牌和未知字段；格式错误或超长行整行丢弃；支持 4 MiB + 64 KiB 采集与 512 KiB 最新完整行截断。
- **更新体验**：手动检查在更新禁用或后台线程未启动时也给出最终结果；`pending.tmp` 替换失败时清理新下载的 exe 并提示保存失败；托盘双击不再先弹菜单。
- 版本号升至 1.2.2（宿主/载荷资源与 UA）。

## [1.2.1] - 2026-12-17

### 修复

- **控制面板布局**：移除像素坐标动态控件与固定 `SetWindowPos` 压窄逻辑，新增状态/保险/更新/诊断控件改写在 `.rc` 控件模板中（按 DLU 布局并加高对话框），修复窗口变窄、控件被裁切点不到的问题。
- **检查更新/诊断包上传误报网络错误**：修复 `net_http.c` 首次读取响应体对 `NULL` 调用 `HeapReAlloc` 的错误；显式解析并拼接 URL query/extra info；修复 `diag.c` 日志行收集的同类 `HeapReAlloc(NULL)` 问题；修复清单 JSON 中文/UTF-8 字段被重复编码导致公告乱码的问题。
- **全局模式白块/异常窗口**：全局枚举过滤 cloaked/最小化/tool/UWP/Shell 窗口；扩充不安全进程黑名单（ShellExperienceHost、StartMenuExperienceHost、SearchHost、TextInputHost、ApplicationFrameHost、SystemSettings、ctfmon、TabTip 等）；替身画面不再给系统/自身/面板窗口建替身，快照后恢复面板可见性；修正 decoy 初始化晚于 guard 初始化。
- **线程与提醒**：所有托盘/面板状态更新强制回到主线程；`SetThreadExecutionState` 仅主线程调用；`guard.degraded` 气泡全局节流为最多 5 分钟一次；更新错误提示区分网络/服务错误与内部错误（附错误码）。
- 版本号升至 1.2.1（宿主/载荷资源与 UA）；1.2.0 因更新检查 bug 无法自动升级到 1.2.1，需要人工覆盖一次 exe，之后自动更新恢复。

## [1.2.0] - 2026-12-17

### 新增 —— 保护保险、提醒与热更新

- **单实例 + 开机自启**：`Local\JiYuBlind.Host` 互斥量防重复实例；`HKCU\...\Run` 开机自启（控制面板可关）；重复启动会通知已有实例显示面板。
- **保护范围持久化与自动恢复**：成功应用后把白名单进程映像名、全局模式和 `LastArmed` 写入 ini；启动/热更新重启后按映像名自动找回窗口并开启保护，新出现的目标窗口在后续 tick 中自动补齐。
- **防睡眠与唤醒自动重设**：armed 时阻止空闲睡眠/息屏；处理 `WM_POWERBROADCAST`、`WM_WTSSESSION_CHANGE`、`WM_DISPLAYCHANGE`，记录 `power.*`/`session.change`/`display.change` 并强制重新下发；增加看门狗记录 `guard.stall` 与 60 秒未开启保护的气泡提醒。
- **降级告警**：注入失败错误码从 `JybMaintain`/shellcode 回传 guard；`SetWindowDisplayAffinity` 返回 8（分层窗口）等失败记 `guard.degraded` 并弹出托盘气泡/写入状态。
- **退出/撤销确认**：已开启保护时退出确认；空白名单应用前确认。
- **托盘提醒与状态**：非模态托盘气泡 + 控制面板状态文本/tooltip，覆盖未开启保护、分层窗口异常、唤醒恢复、更新就绪/失败、诊断包上传等。
- **热更新（下次启动生效）**：后台拉取 `/update/check` 签名清单（离线 ECDSA P-256 公钥内嵌、`X-JYB-Sig` 验证），校验版本/通道/架构/SHA-256/大小后下载到 `%LOCALAPPDATA%\JiYuBlind\updates`；下次启动 `--apply-update` 助手等待旧进程退出、备份并原子替换，失败恢复旧版；失败版本自动跳过；支持服务端公告与检查周期热更新。
- **详细日志与自动诊断包**：本地日志新增上述事件；默认每 120 分钟上传“上次成功后新增”的事件日志 + 脱敏保护/环境快照到 `/diag`（控制面板可改间隔，0=关闭，单包上限 512KB，失败不推进 checkpoint）；`env.txt` 去掉泄露用户名的日志路径。
- **配置项**：`[Config] AutoStart`、`[Guard] PreventSleep/AutoRestore/LastArmed/GlobalMode/WhiteListExe`、`[Telemetry] DiagIntervalMin`、`[Update] Url/Key/Channel/Enabled/CheckIntervalMin`。
- **诊断包/版面**：控制面板新增状态文本、开机自启/防睡眠/自动恢复勾选、自动上传间隔输入、版本号、检查更新/立即上传按钮。

### 改动

- 版本号统一升到 1.2.0（宿主/载荷版本资源、`JYB_VERSION_STR`、User-Agent）；资源版本 `1.2.0.0`。
- `guard.job`/`guard.degraded` 能区分错误码；`guard.summary` 状态同步到 UI。
- 新增 `net_http.c`（HTTPS-only WinHTTP 封装）、`notify.c`、`safety.c`、`update.c`、`diag.c`；新增 `update_keys.h` 公钥文件。
- 兼容旧 `JiYuBlind.ini`（缺省字段取默认值）；`JiYuBlind.ini` 模板更新为 1.2.0 分层密钥配置。

### 已知限制

- 1.1.0 客户端没有拉取/更新代码，首次升级到 1.2.0 仍需人工（或已有远程管理工具）替换一次 exe+ini；1.2.0 之后才由热更新接管。
- 分层窗口（per-pixel-alpha）的 `err=8` 仍是 WDA 已知边界，只能告警/记录，不能靠该版本修复。

## [Unreleased]

### 新增 —— 诊断日志与远端上报

- **结构化诊断层**（`telemetry.c/.h`）：本地 JSONL（`%LOCALAPPDATA%\JiYuBlind\logs`，4MB × 4 轮转），
  记录启动、注入每一步失败原因、对账结果与每分钟状态汇总；队列满/管道断/上传失败都只丢日志，不影响主功能。
- **载荷 → 宿主回传**（`payload/telemetry_protocol.h`）：载荷只写命名管道 `\\.\pipe\JiYuBlind.tel.<宿主pid>`，
  不落盘、不发网络；宿主用 `GetNamedPipeClientProcessId` 校验来源，只接收自己注入过的进程。
- **远端上传**（WinHTTP）：`POST` NDJSON 到 `[Telemetry] Url`，`X-JYB-Key` 鉴权；2xx 删批次，
  4xx 丢弃，5xx/超时指数退避。默认只传告警/错误与会话汇总，不开远端时本地日志照常完整。
- **崩溃转储**：`SetUnhandledExceptionFilter` + `MiniDumpWriteDump`，dump 落在日志目录并记一条 `crash` 事件。
- **诊断包**：右键菜单新增"导出诊断包 / 打开日志目录"，导出日志与环境快照（不含窗口标题、路径、用户名）。

### 说明

- 上报只发生在宿主进程，且只上行、不接收远程指令；这是为了不把"注入器 + 联网"变成杀软眼里的 C2 特征。
- `[Telemetry] Mode` 默认 1（只传警告/错误）；`Url` 留空则只写本地。

## [1.1.0] - 2026-11-16

### 修复 —— "用着用着就失效"

三类症状（隔一段时间失效 / 浏览器全屏或多标签窗口被看到 / 被远控后失效）实测同源：
**亲和性只跟 HWND 走，窗口一重建就清零，而旧实现只在窗口创建事件里注入一次、白名单还按 HWND 记账。**

实测证据（`diag/reset_probe.c` + `diag/recreate_target.c`，Win11 26200.9711）：

| 动作 | 亲和性 |
|---|---|
| 隐藏→显示 / 切全屏 / 最小化还原 / 改分辨率再还原 / 置顶切换 | 保持不变 |
| 窗口销毁 + 同进程新 HWND 重建 | 归零（旧版此时开始裸奔） |

### 新增

- **载荷内守护线程**（`payload.c`）：`JybMaintain` 之后在目标进程里装 `EVENT_OBJECT_CREATE/SHOW` 钩子 + 1s 兜底扫描，
  把本进程所有可见顶层窗口的亲和性对齐；新建窗口首次设置失败（无 DWM 重定向表面）50ms 后重试。实测新窗口 250ms 内补齐。
- **宿主对账模块**（`guard.c` / `guard.h`）：2s 一拍按进程下发、15s 重试失败项、60s 全量重发；
  白名单改为**按进程 + 映像名**记账，窗口重建/进程重启后自动重绑。
- **远控/会话相关唤醒**：`WM_DISPLAYCHANGE` / `WM_SETTINGCHANGE` / `WM_WTSSESSION_CHANGE`（`WTSRegisterSessionNotification`）都会触发一次对账。
- **退出/崩溃收手**：载荷守护线程等宿主进程句柄，宿主消失即把窗口还原为 `WDA_NONE`，不留"永远抓不到"的窗口。
- **自检开关** `JYB_TEST_HWND` 升级：直接把该窗口所属进程加入白名单并开启对账，便于无人值守验证。

### 改动

- WinEvent 钩子不再在 UI 线程里同步注入（`EnumProcessModulesEx` + `CreateRemoteThread` + `Wait`），只投递一次合并唤醒；
  注入全部移到 guard 的 worker 线程 —— 修掉"窗口一多消息循环被堵、钩子事件被丢"的老问题。
- 载荷临时文件改为 `%TEMP%\jyb_payload_<位数>_<pid>.dll`（固定名 + 每进程一份）：旧实现每次注入换新文件名，
  配合新的对账定时器会把同一个 DLL 在目标进程里装第二份并堆积临时文件；现在命中已加载模块直接调用。
- 注入入口 `JybApply` → `JybMaintain({hwnd, affinity, owner_pid})`，`JybApply` 保留为兼容别名。

### 性能

- 目标进程内守护 ≈ **0.16% 单核**（事件驱动 + 1s 扫描）；宿主对账 ≈ **0%**；全局模式下同上。

### 证据脚本

- `diag/reset_probe.c` / `reset_probe_result.txt`：亲和性在各类事件后的存活矩阵
- `diag/recreate_target.c`：模拟"同进程销毁重建窗口"，并在 +250ms / +1200ms 取样
- `diag/shot.ps1`：GDI BitBlt 抓屏存 PNG + 取指定点颜色，用来验证"抓到的画面里有没有这个窗口"

## [1.0.0] - 2026-10-02

### 新增

- **配置持久化**：设置可保存到 exe 同目录下的 `NoMoreCapture.ini`，启动时自动恢复（白名单/全局、穿透/黑块、老板键与热键、背景图路径、缩放比例）。
- **自定义背景图**：支持在控制面板中选择任意 PNG/JPG/BMP/GIF/TGA 图片作为主窗体背景，路径无效时自动回退到内置背景。
- **自定义缩放比例**：主窗体背景支持百分比缩放（5%–1000%），使用 Catmull-Rom 锐利插值（`stb_image_resize2.h`），避免双线性缩放发糊。
- **背景预览窗口**：应用前可实时预览「自定义背景 + 缩放比例」的最终效果，点击任意位置关闭。
- **WinEvent 钩子**：全局模式下自动保护之后新创建/显示的窗口。

### 修复

- 修复 `CreateDialogParamW` 最后两个参数顺序/类型颠倒的问题（x86 下会出错）。
- 修复老板键 F12 判断逻辑与错误的 `break`，避免「应用」流程被静默跳过。
- 修复 `WM_DESTROY` 中 `UnregisterHotKey` 使用错误窗口句柄。
- 修复注入后 `WaitForSingleObject` 超时仍释放 Shellcode 内存，可能导致目标进程崩溃。
- 修复 `InitCommonControlsEx` 被注释，导致老板键热键控件无法创建。
- 修复 DIB `biSize` 取值错误、缺失的函数原型、指针类型不匹配等编译警告（构建做到 0 警告 0 错误）。