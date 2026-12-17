# Context

1.2.0 在实际机器上反馈 3 个问题，已定位到明确代码缺陷：
1. 控制面板变窄、控件看不清/点不到：新增控件用像素坐标动态创建，并把 DLU 模板对话框硬 `SetWindowPos` 成 330x374 像素，两套坐标混用，原右侧/底部控件被裁掉。
2. 检查更新/诊断包上传显示“网络错误”：`net_http.c` 读响应体首次调用 `HeapReAlloc(heap, 0, NULL, n)`，Windows 上返回 NULL，导致任何带响应体的 200/4xx/5xx 都被误判为本地 `ERROR_OUTOFMEMORY(14)` 并显示成网络错误；`diag.c` 的 `append_buf` 有同样的 `HeapReAlloc(NULL)` 缺陷，导致诊断包只剩 snapshot。
3. “全部窗口”应用后出现固定白色空白窗口：全局模式枚举未过滤 cloaked/tool/UWP/Shell 窗口，也没把 ShellExperienceHost/StartMenuExperienceHost/SearchHost/TextInputHost/ApplicationFrameHost 等加入不安全进程黑名单；payload 会把这些进程内可见顶层窗口全部设 WDA，容易把系统 Shell/UWP 透明/浮层窗口搞成空白块。另存在 decoy 在全局模式给控制面板/系统窗口建不可点击替身、`decoy_enable` 早于 `guard_init` 访问未初始化锁、以及 worker 线程直接调用 UI API 的风险。`config_save` 无条件写 `LastArmed/GlobalMode` 且默认 `AutoRestore=1` 会让问题重启后自动复现，看起来“去不掉”。

需要发 **1.2.1** 修复；由于 1.2.0 的更新检查被 `HeapReAlloc(NULL)` 阻断，现有 1.2.0 机器不能自动发现 1.2.1，需要再人工替换一次 exe（ini 可沿用），1.2.1 起恢复自动更新。

# 实施方案

## 1. 修复网络与诊断包（`net_http.c` / `diag.c` / `update.c`）
- `NoMoreCapture-main/NoMoreCapture/net_http.c`：
  - 响应体缓冲首次分配用 `HeapAlloc`，已有缓冲才用 `HeapReAlloc`；调整 `buf_len/avail/max_body` 检查顺序，避免溢出。
  - 显式设置 `URL_COMPONENTS.lpszExtraInfo` 并拼接 `path + extra` 作为 `WinHttpOpenRequest` 的对象名（保留现有 query 行为，去掉隐式依赖），确保 `/update/check?...` 与 `/update/download?...` 的 query 完整。
  - 保留 HTTPS-only（localhost 测试例外）、禁重定向、`X-JYB-Sig` 捕获；可记录 `WinHttpSetOption` 失败但不影响主流程。
- `NoMoreCapture-main/NoMoreCapture/diag.c`：
  - `append_buf` 在 `*buf == NULL` 时用 `HeapAlloc`，否则 `HeapReAlloc`；修复日志行收集后诊断包会包含实际事件。
  - 保持单包 512KB 上限、只保留最近完整行的截断逻辑。
- `NoMoreCapture-main/NoMoreCapture/update.c`：
  - 区分错误：网络/HTTP 错误显示“网络/服务端错误（错误码）”，本地 OOM 等显示“内部错误（错误码）”，不再一律叫网络错误；事件仍记录 `update.check` 细节。
  - 所有格式化的 ASCII 参数（channel/arch/version）可先转宽字符串或用安全的宽格式，避免依赖 `%hs` 的边界行为。
- 线上协议不变，`server.js` 无需改。

## 2. 修复控制面板布局（`control_panel.c` / `NoMoreCapture.rc` / `resource.h`）
- 删除 `create_extra_controls()` 里的像素布局与 `SetWindowPos(hwnd, ..., 330, 374, ...)`。
- 把新增控件全部写进 `NoMoreCapture.rc` 的 `IDD_CONTROL_PANEL`（按 DLU 布局，对话框高度从 217 增加到约 310–320 DLU）：
  - 状态区：`GROUPBOX "保护状态"` + 多行 `LTEXT` `IDC_PROTECT_STATUS`；
  - `IDC_AUTOSTART`「开机自启动」、`IDC_PREVENT_SLEEP`「保护时防止睡眠/息屏」、`IDC_AUTO_RESTORE`「启动时恢复上次保护」；
  - `IDC_VERSION_TEXT` 版本标签；
  - `IDC_DIAG_INTERVAL` 输入框 + 标签；
  - `IDC_CHECK_UPDATE`、新增 `IDC_DIAG_UPLOAD_NOW`（与菜单命令 `ID_DIAG_UPLOAD_NOW` 分开，避免 ID 混用）。
- `control_panel.c`：`WM_INITDIALOG` 只负责从 `ctx` 初始化这些控件（`CheckDlgButton` / `SetDlgItemInt` / `SetDlgItemText` 版本号），不再动态建窗；`WM_COMMAND` 处理 `IDC_DIAG_UPLOAD_NOW`（上传诊断包）和 `IDC_CHECK_UPDATE`；空白名单确认保留。
- 保持 `IDC_SAVE_CFG` 语义一致：应用时统一保存配置（或明确沿用 f_h），`config_save` 一次即可，别一处无条件、一处看 f_h。
- 面板 `WM_CLOSE` 保持隐藏；确认布局在 100%/125%/150% DPI 下无控件越界或重叠。

## 3. 修复全局模式白块与注入范围（`guard.c` / `core_implement.c` / `decoy.c` / `main.c` / `notify.c`）
- `NoMoreCapture-main/NoMoreCapture/core_implement.c` `is_unsafe_process_pid` 扩充黑名单：`ShellExperienceHost.exe`、`StartMenuExperienceHost.exe`、`SearchHost.exe`、`TextInputHost.exe`、`ApplicationFrameHost.exe`、`LockApp.exe`、`SystemSettings.exe`、`sihost.exe`、`ShellHost.exe`、`dllhost.exe`、`RuntimeBroker.exe`、`taskhostw.exe`、`ctfmon.exe`、`TabTip.exe`、`ScreenClippingHost.exe` 等，全局模式不再注入这些系统/Shell/UWP 进程。
- `NoMoreCapture-main/NoMoreCapture/guard.c`：
  - `guard_global_enum` 增加 `!IsIconic`、`DwmGetWindowAttribute(DWMWA_CLOAKED)==0`、过滤 `WS_EX_TOOLWINDOW`；`guard_is_system_window` 增加 `ForegroundStaging`、`Windows.UI.Core.CoreWindow`、`ApplicationFrameWindow`、`TopLevelWindowForOverflowXamlIsland` 等类排除。
  - 全局枚举和移除路径使用同一套安全过滤，避免再次注入 Shell/UWP/IME/cloaked 窗口；`guard.degraded` 气泡改为全局节流 + 聚合文本（例如最多 1 次/5 分钟，避免全局模式很多进程刷屏）。
- `NoMoreCapture-main/NoMoreCapture/decoy.c`：
  - 全局替身收集目标时排除自身进程（`GetCurrentProcessId`）、`panel_hwnd`、`is_unsafe_process_pid`、tool window/隐藏失效窗口；保留 cloak 过滤。
  - `decoy_snapshot_desktop` 隐藏 `panel_hwnd` 后必须按原可见状态恢复面板，不能永久隐藏。
  - `main.c` 调整启动顺序，把 `decoy_init/decoy_enable` 移到 `guard_init` 与 `g_ptr_ctx = &ctx` 之后，避免 `Mode=1` 时 `guard_count` 访问未初始化 `guard.lock`。
- 线程安全加固：
  - `notify_refresh_status` 若当前线程不是主窗口线程，只调用 `notify_refresh_status_async`，绝不在 worker 线程 `SetDlgItemTextW`/`Shell_NotifyIconW`。
  - `guard_tick` 被 `guard_arm`/`guard_flush` 从 worker 线程调用时，不直接调用 `safety_update_power`（`SetThreadExecutionState` 是线程级状态）；由主线程定时器/UI 线程负责睡眠阻止状态，避免状态挂错线程。
  - `safety_update_power` 的 `sleep_blocked` 只在主线程读写。
- 如果白块来自已持久化的 `Mode=1` 或旧的 `LastArmed/GlobalMode=1`：默认不替用户重置配置，但修复过滤后重启不会再次注入系统窗口；发布说明提醒可在控制面板关闭“启动时恢复上次保护”并重新应用，或确认未开启实验替身。

## 4. 版本 1.2.1、构建、发布与说明
- `telemetry.h` 的 `JYB_VERSION_STR`/`JYB_VERSION_WSTR` 与宿主/payload `.rc` 升到 `1.2.1`；同步 README/CHANGELOG 修复说明。
- 重新编译 Release x64/Win32（v143 本机验证，正式发布保持 v145 或当前工具集）；
- 重新打包 `dist/JiYuBlind-friends-x64`（exe 保持新版本，ini 沿用当前 keys，如用户旧 ini 可用可只替换 exe 下发）；
- 用 `.release-keys/private.pem` 签名 1.2.1 清单并 `tools/jyb-release.js publish` 到线上（服务器已有 1.2.0 发布；1.2.1 发布后 `/update/check` 应返回 1.2.1）；
- 明确告知用户：**1.2.0 因更新检查 bug 不能自动升级，需要人工把这版 1.2.1 的 exe 覆盖一次**；1.2.1 起检查更新/诊断包/自动更新恢复正常。

# 验证

- 服务端：`cd server/jyb-ingest && node --test test.js` 保持全绿。
- 客户端构建：MSBuild Release x64 与 Win32 均 0 error；检查 `JiYuBlind.exe` 含 `1.2.1`。
- 网络修复：在测试机用 `JYB_UPDATE_URL=https://jyb-ingest.enzonic.dev` / `JYB_UPDATE_KEY=<ini key>` 点“检查更新”，确认不再出现 `request failed err=14`，状态显示当前已是最新版本或发现 1.2.1；点“立即上传诊断包”确认成功且服务端 `/diag/list` 收到含日志行的包（`raw_bytes` 大于仅 snapshot）。
- 面板：在 100% 与 125% DPI 下打开控制面板，确认全部旧控件、状态文本、3 个勾选框、诊断间隔、检查更新/立即上传按钮都可见且可点击；窗口尺寸与模板一致，不再被压窄。
- 白块：在测试机分别用白名单模式和“全部窗口”模式应用；检查 `guard` 日志不再出现对 ShellExperienceHost/StartMenuExperienceHost/SearchHost/TextInputHost/ApplicationFrameHost 等的 `guard.job`；确认屏幕无不消失的白色空白窗口；如仍出现，用 `WindowFromPoint`/类名/进程名确认并检查是否 `JiYuBlindDecoyWnd` 或 `#32770` 面板。
- 回归：重启/热更新后自动恢复保护、错误 8 降级气泡聚合节流、退出确认、空白名单确认、开机自启/防睡眠设置。
- 发布：签名并发布 1.2.1，`/update/check?version=1.2.0` 返回 1.2.1 且签名校验通过；人工替换一台 1.2.0 测试机后再次检查更新应能发现/安装后续版本。
