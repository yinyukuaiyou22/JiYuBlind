# JiYuBlind

用纯 C 和原生 Windows API 实现的窗口隐私工具。用户可以选择一个或多个窗口，尝试将其从截图、录屏或屏幕共享画面中排除。

**1.2.4 的状态限制**。“已应用”表示程序收到该窗口的成功结果，实际画面取决于录制方式。“已停止”可能在请求排队后就出现，当前界面无法确认所有窗口都已完成停止操作。详见[验收记录](../docs/1.2.4-implementation-report.md)。

单文件 exe，静态 CRT（/MT），免运行库，双击即用。

## 目录

- [功能](#功能)
- [原理](#原理)
- [架构支持](#架构支持)
- [编译](#编译)
- [使用](#使用)
- [诊断日志与远端上报](#诊断日志与远端上报)
- [自检与排查开关](#自检与排查开关)
- [已知边界](#已知边界)
- [验证与证据](#验证与证据)
- [仓库结构](#仓库结构)
- [来源与声明](#来源与声明)

## 功能

- 多窗口并行保护：控制面板列出当前可见顶层窗口；选择一个窗口点击“应用”把它加入保护名单，可继续选择其他窗口并点击“应用”，多个窗口同时受保护。
- 穿透模式：抓屏里受保护窗口完全不显示（WDA_EXCLUDEFROMCAPTURE）。
- 按窗口管理：选中已保护的窗口再次点击“取消保护”，只移除该窗口；从托盘/悬浮窗菜单选择“停止保护”停止全部；目标窗口关闭时只移除失效窗口并提示剩余保护数量。
- 重名窗口本地区分：仅在本机列表里用应用名、窗口位置和列表编号区分重名窗口，不解析显示文本、不落盘也不写日志。
- 自动对账：对保护名单中的每个目标 HWND 分别下发与守护，同进程的多个窗口互不覆盖；窗口句柄失效时自动移除并提示。
- 全屏范围检测与待确认：区分普通/最大化/全屏（按窗口所在显示器物理像素判定，含左侧副屏负坐标）；原窗口自己全屏或无关窗口全屏不打扰；同应用新窗口全屏提示“全屏窗口尚未加入。请刷新列表，选择该窗口并点击应用。”，不自动加入/预选/应用；原窗口关闭时只移除失效窗口并合并提示其余已应用数量；同名/多候选/显示器信息不可得时提示“全屏待确认。请核对当前窗口。”；同一异常只提醒一次，解除后重现（含 60 秒内，不受通用同文案去重影响）才重新提醒；面板状态区单独显示窗口模式，面板/托盘共用状态。
- 计数分离：面板“已保护”只统计成功数；同时存在成功与处理中/失败时显示“已应用 1，处理中 1”或“已应用 1，失败 1”，处理中或失败窗口不显示为成功；停止或覆盖后的迟到注入结果作废。
- 面板两行状态与托盘摘要：第一行（`IDC_SCOPE_HINT`，1052）显示当前选中窗口的结果或范围异常，第二行（`IDC_SUMMARY_HINT`，1048）显示名单汇总或下一步；`IDC_PROTECT_STATUS`（1040）只放窗口模式、失败/停止失败原因、公告、更新与诊断包状态；托盘只显示全局计数摘要，详细原因留在面板与托盘 tooltip。
- 偏好设置：开机自启、保护时防睡眠、自动诊断包上传间隔、悬浮窗背景/缩放；偏好以临时副本原子保存，失败回滚。
- 诊断与更新：本地结构化日志、导出诊断包、增量白名单诊断包上传、签名热更新（下次启动生效）。
- 旧规则暂停：历史版本保存的全局/白名单/替身画面/老板键规则不再自动执行或恢复，原配置保留在 ini 中。

## 原理

### 为什么必须注入

SetWindowDisplayAffinity 有一个硬性限制：只能修改本进程拥有的顶层窗口，跨进程调用直接失败。所以必须让目标进程自己执行这次调用。本项目用两条载体，DLL 注入为主、shellcode 兜底：

1. DLL 注入（主路径）。exe 以 RCDATA 内嵌 payload32.dll / payload64.dll，运行时释放到 `%LOCALAPPDATA%\JiYuBlind\payload\jyb_payload_<位数>_<内容哈希>.dll`（按内容哈希复用同一份文件，落盘/复用前逐字节比对，避免被预置同名 DLL；稳定文件被占用时才退回 `%TEMP%` 随机名临时文件）。目标进程内 LoadLibraryW 加载后，找到远端模块基址、解析 PE 导出表拿到 JybMaintain 的 RVA，用 CreateRemoteThread 调用 JybMaintain({hwnd, affinity, owner_pid})。
2. shellcode（兜底）。解析目标进程 user32.dll 的导出表（自定义 hash 匹配），拼一段 16 / 40 字节的机器码，VirtualAllocEx + WriteProcessMemory + CreateRemoteThread 直接执行，不落地文件。DLL 路径被拦（杀软、临时目录只读等）时自动回落。

### 为什么它不会用着用着就失效

显示亲和性是每个窗口一份的状态，存在内核里、跟着 HWND 走。实测（Windows 11 26200，原始输出见 `docs/evidence/05-亲和性存活矩阵-原始输出.txt`）：

| 触发动作 | 亲和性 |
|---|---|
| 同一 HWND 上隐藏再显示 | 保持 |
| 切全屏（改样式并铺满屏幕）、最小化再还原 | 保持 |
| 分辨率 1920x1080 改成 1280x720 再还原（远控接入的典型副作用） | 保持 |
| 置顶 / 取消置顶、被别的窗口压住 | 保持 |
| 窗口销毁后用新 HWND 重建（浏览器切 HTML5 全屏、GPU 进程重启、应用自己重建主窗口等） | 归零 |

因此当前版本采用多窗口守护模型：

1. 载荷内守护。`JybMaintain` 把传入的 HWND 加入本进程的保护名单（最多 128 个），逐个设置并守护亲和性，绝不扩散到同进程未选中的窗口；撤销某一个目标只还原该 HWND，退出或宿主消失时还原全部目标。
2. 宿主对账。`guard.c` 按 HWND 维护当前保护名单与每个目标的下发槽位，每拍检查名单中的窗口/进程并分别下发；同进程的多个窗口和跨进程窗口可以并行保护；失效或不安全的窗口只从名单移除并提示剩余窗口数量。
3. 全量重发与事件唤醒。定时器、显示/电源/会话变化会触发重新下发，防止载荷守护线程意外退出；所有阻塞注入都在 worker 线程，UI 线程只做记账与状态刷新。

载荷守护线程会等宿主进程句柄，宿主退出或崩溃时把目标窗口还原成 WDA_NONE，不会留下永远抓不到的窗口。

## 架构支持

| 运行版本 | 处理 64 位目标 | 处理 32 位目标 |
|---|---|---|
| x64（推荐） | 可以 | 可以 |
| x86 | 操作系统禁止 32 位进程向 64 位进程 CreateRemoteThread，安全跳过 | 可以 |

x64 版才是完整形态。x86 版遇到 64 位目标不会崩，只是不生效。

实测矩阵（注入后从目标进程外部读回）：x64 宿主对 x64 / x86 目标，x86 宿主对 x86 目标，都返回 0x11；x86 宿主对 x64 目标被系统拒绝，程序存活。

## 编译

- 工具链：Visual Studio 2026，工程固定 PlatformToolset=v145。用 VS2022 / VS2019 打开会报 MSB8020，需要重定目标或装 v145 生成工具。只想在本机验证时可以用 `/p:PlatformToolset=v143` 覆盖，嵌套的 payload 工程会跟随同一个工具集。
- 架构：x64 与 Win32 都是 Release 配置，静态 CRT（/MT），产物为单个 exe。
- 注入载荷自动编译：主工程里的 BuildInjectedPayloads 目标会先编 payload/payload.vcxproj 的 Win32 与 x64 两份，再把 DLL 复制成 payload32.bin / payload64.bin 供资源嵌入，不需要手动先编 DLL。嵌套构建会继承宿主的 `$(PlatformToolset)`，命令行覆盖工具集时不会掉回默认值。

```bat
msbuild NoMoreCapture\NoMoreCapture.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild NoMoreCapture\NoMoreCapture.vcxproj /p:Configuration=Release /p:Platform=Win32 /m
```

产物：x64\Release\JiYuBlind.exe 与 Release\JiYuBlind.exe。

### 代码签名与误报治理（强烈建议）

未签名的注入类程序很容易被 Defender / 杀软启发式拦。构建时如果设置了证书环境变量，工程会自动签名：payload DLL 在复制成 `.bin` / 嵌入 exe **之前**签名，最终 exe 在链接完成后签名。

```bat
rem 方式一：PFX 文件
set JYB_SIGN_PFX=D:\certs\jygbl.pfx
set JYB_SIGN_PASSWORD=...

rem 方式二：证书库指纹
set JYB_SIGN_THUMBPRINT=ABCDEF0123456789...

msbuild NoMoreCapture\NoMoreCapture.vcxproj /p:Configuration=Release /p:Platform=x64 /m
```

也可以对已构建的文件手动签名：

```powershell
powershell -ExecutionPolicy Bypass -File sign.ps1 -Path x64\Release\JiYuBlind.exe
powershell -ExecutionPolicy Bypass -File sign.ps1 -Path payload_out\x64\payload64.dll
```

要点：

- EV 代码签名证书对 SmartScreen 立刻有效；OV 证书需要积累信誉。
- payload DLL 必须在嵌入 exe 之前签名，否则内嵌的那份仍是未签名版本。构建集成已经按这个顺序执行。
- 遭遇误报时向微软 WDSI 提交：https://www.microsoft.com/en-us/wdsi/filesubmission
- 不要加壳、混淆或反调试；这些只会提高 ML 评分。

## 使用

1. 双击 JiYuBlind.exe，托盘出现图标，控制面板自动打开。
2. 在窗口列表中选择要保护的窗口，点击“应用”将其加入保护名单；可继续选择其他窗口并点击“应用”，多个窗口会并行保护。按钮变为“取消保护”时，再次点击只移除当前选中的这个窗口。
3. 也可从托盘/悬浮窗菜单选择“停止保护”，停止全部受保护窗口；某个目标窗口关闭时只移除该窗口并提示。
4. 点击“偏好设置”可改开机自启、诊断上传间隔、悬浮窗背景与缩放；保存会校验输入并以原子方式写入 ini。
5. 旧版本保存的全局/白名单/替身画面/老板键配置仍保留在 ini 中，但不再执行或自动恢复。

### 配置项（JiYuBlind.ini，与 exe 同目录）

```ini
[Config]
WhiteList=1        ; 旧规则字段，保留但不自动启用
Transparent=1      ; 1=穿透(WDA_EXCLUDEFROMCAPTURE)
BossKey=0          ; 旧老板键字段，保留但不自动启用
HotKeyVk=0         ; 旧字段
HotKeyMods=0       ; 旧字段
Scale=100          ; 悬浮窗背景缩放百分比（偏好设置可改）
Background=        ; 自定义背景图路径（偏好设置可改）
Mode=0             ; 旧替身画面字段，启动时强制按 0 处理
DecoyImage=        ; 旧字段
AutoStart=1        ; 1=开机自启（写入 HKCU Run），0=关闭（偏好设置可改）

[Guard]
PreventSleep=1     ; 1=保护开启时阻止空闲睡眠/息屏
AutoRestore=1      ; 旧规则字段，现在不会自动恢复保护
LastArmed=0        ; 旧运行时字段，仅用于首次提示“旧规则已暂停”
GlobalMode=0       ; 旧运行时字段
WhiteListExe=      ; 旧运行时字段

[Telemetry]
Url=               ; 诊断上报地址，如 https://logs.example.com/ingest；留空=只写本地
Key=               ; 上报鉴权头 X-JYB-Key（写入专用共享密钥）
Mode=1             ; 0=只本地 1=只传告警/错误+会话汇总 2=全量
DiagIntervalMin=120 ; 自动上传增量诊断包间隔（分钟，0=关闭）；偏好设置可改

[Update]
Url=               ; 更新服务 base；留空则由 Telemetry.Url 去掉 /ingest 推导
Key=               ; X-JYB-Update-Key（更新专用只读密钥，和上报 key 分开）
Channel=friends    ; 更新通道
Enabled=1          ; 1=允许后台检查/下载更新
CheckIntervalMin=360 ; 检查周期（分钟），服务端清单可在 30..1440 范围内覆盖
```

`.ini` 里的 `[Telemetry] Key` / `[Update] Key` 会随客户端分发，只用于写入日志或下载更新；读取日志/诊断包用的 `JYB_REPORT_KEY` 和发布版本用的 `JYB_ADMIN_KEY` **不写进客户端**，只配置在管理员本机和服务端环境变量。

### 诊断日志与远端上报

每次运行都会在 `%LOCALAPPDATA%\JiYuBlind\logs\telemetry.jsonl` 写结构化日志（JSONL，4MB × 4 轮转）。
托盘/主窗口右键菜单里新增了：

- **导出诊断包**：把日志、脱敏环境快照复制到一个 `diag_<时间>` 文件夹并打开，压缩后发给开发者即可。
- **打开日志目录**：直接定位到日志文件。
- **立即上传诊断包**：立即把“上次成功上传之后新增”的详细日志 + 保护状态快照上传到 `/diag`（默认每 120 分钟自动上传一次，可在控制面板修改间隔，0=关闭；单包上限 512KB，失败不推进进度）。
- **检查更新**：立即触发一次更新检查（默认后台每 6 小时检查，不打断当前保护）。

### 保护保险与热更新

- **单实例 + 开机自启**：同一用户会话只允许一个宿主进程；开机自启写入 `HKCU\...\Run`，偏好设置可关。启动/热更新后不再自动恢复旧规则，需要重新选择目标窗口并应用。
- **防睡眠与唤醒重设**：保护开启时用 `SetThreadExecutionState` 阻止空闲睡眠/息屏；收到休眠/唤醒、锁屏/解锁、远控连接、分辨率变化事件后记录 `power.*`/`session.change`/`display.change` 日志并重新校验保护名单里的全部目标窗口；合盖/电源策略/强制关机无法阻止，但恢复后会重新校验。
- **降级告警**：当目标窗口 `SetWindowDisplayAffinity` 返回错误 8（分层窗口）或其他注入失败时，记录 `guard.degraded` 并在托盘状态/气泡提示“窗口无法防录屏”；这类分层窗口仍是已知限制，不能靠重启解决。
- **退出/撤销确认**：已开启保护时退出程序先确认。
- **热更新**：后台向 `/update/check` 拉取最新发布清单，验证内置 ECDSA P-256 公钥签名、校验版本/通道/架构/大小/SHA-256 后下载到 `%LOCALAPPDATA%\JiYuBlind\updates`；下次启动最早阶段由新 exe 的 `--apply-update` 助手等待旧进程退出、备份旧 exe、替换并启动新 exe，失败会恢复旧版并记录失败版本避免死循环。1.2.1 起自动更新已恢复；1.2.3 修复了 1.2.2 只能保护单窗口的回归，可通过热更新从 1.2.1/1.2.2 升级。
- **提醒方式**：只使用托盘气泡 + 控制面板状态文本 + 托盘 tooltip，不弹异常模态框；`guard.summary` 每分钟汇总处于 `some processes not protected` 状态时会持续显示异常数。

日志的来源分两段：宿主（本 exe）记录启动、注入每一步失败原因、对账结果、崩溃；
载荷（注入到目标进程的 DLL）只通过命名管道 `\\.\pipe\JiYuBlind.tel.<宿主pid>` 上报
关键步骤（钩子安装、补设失败计数、宿主消失），**不在第三方进程里落盘或发网络**。

远端上报是可选功能，默认只传警告/错误和每分钟一次的对账汇总，不传窗口标题、路径和用户名。
本地日志始终完整保留，关掉远端不影响排查。

服务端只需要一个 HTTP 端点：接收 `POST`，`Content-Type: application/x-ndjson`，
每行一条 JSON 事件，返回 2xx 即视为接收成功；`400/413/415/422` 会被视为坏批次丢弃，
`401/403/404` 保留并退避重试（通常是密钥或路由配错，修好后积压会自动补传），
`5xx`/超时按 5 秒起指数退避重试。事件字段：

```text
t(UTC 时间) sid(本次运行 id) ver(版本) os(10.0.x) arch(x64/x86) comp(H/P)
ev(事件名) lvl(1信息 2警告 3错误) pid img(映像名) a b c(数值槽) msg(简述)
```

常用事件：`app.start`、`guard.arm`、`guard.job`、`guard.summary`、`guard.rebind`、
`inject.fail`（msg=失败步骤）、`inject.done`、`payload.maintain`、`payload.set_fail`、`crash`；
  1.2.0 新增 `guard.degraded`、`guard.rearm`、`guard.restore`、`guard.stall`、`power.suspend/resume`、`power.hold`、`session.change`、`display.change`、`autostart.set/fail`、`update.check/download/verify_fail/staged/apply_ok/apply_fail/notice`、`diag.upload/fail`。

服务端可以用任何能收 HTTP 的东西，仓库里自带一个可部署的实现：
[`server/jyb-ingest`](../server/jyb-ingest/README.md)（Node + Postgres），
提供 `/ingest`、`/report`、`/timeline` 和一个网页报告页；也可以换成
OpenObserve / VictoriaLogs 这类单二进制日志库。

拉报告不用开浏览器（`JYB_REPORT_KEY` 使用报告专用密钥，不再复用客户端的 `Telemetry.Key`）：

```bash
py -3 tools/jyb-report.py                        # 最近 24 小时汇总
py -3 tools/jyb-report.py --hours 72             # 最近 3 天
py -3 tools/jyb-report.py timeline --sid <sid>   # 单个会话时间线（含事件时间/接收时间）
py -3 tools/jyb-report.py diag-list --sid <sid>  # 查看该会话自动上传的诊断包
py -3 tools/jyb-report.py diag --sid <sid> --out bundle.ndjson
```

服务端接口与发布工具见 [`server/jyb-ingest/README.md`](../server/jyb-ingest/README.md)；发布签名清单/更新包使用 `node tools/jyb-release.js ...`（私钥放 `.release-keys/`，不要提交）。

隐私与误报提示：客户端只做单向出站 HTTPS 请求（诊断事件、增量诊断包、拉取签名清单/更新包），不接受任何入站远程指令；更新包只在下次启动由助手模式替换。诊断包不包含窗口标题、路径、用户名或密钥，环境快照只保留版本/系统/架构/端点/会话 id。如果发布版不想默认联网，把 `Mode` 设为 0 或留空 `Url` 即可；也可以构建时用 `JYB_TELEMETRY_DEFAULT_URL` / `JYB_UPDATE_DEFAULT_URL` / `JYB_UPDATE_DEFAULT_KEY` 宏写入默认值。

### 自检与排查开关

- JYB_TEST_HWND：旧版自检开关已移除；请通过控制面板选择窗口并应用进行验证。
- JYB_INJECT_LOG=1：额外写日志到 %TEMP%\jyb_inject_log.txt（注入步骤）和 %TEMP%\jyb_payload_log.txt（载荷守护线程）。
- JYB_TELEMETRY_URL / JYB_TELEMETRY_KEY：覆盖 ini 里的上报地址与令牌，不重新编译就能换端点。
- JYB_UPDATE_URL / JYB_UPDATE_KEY：覆盖 ini 的 `[Update]` 更新地址/密钥，便于本地测试。
- JYB_DIAG_INTERVAL_MIN：覆盖自动诊断包上传间隔（分钟，0=关闭，便于测试）。

## 已知边界

挡不住的，按抓屏路径分而不是按软件品牌分：

- 镜像驱动或显示驱动层采集。AnyDesk、TeamViewer、向日葵、ToDesk 都可能挂镜像驱动或走自己的视频驱动，这类采集发生在合成进抓屏表面之前，WDA 管不到。被远控时画面是否被挡，取决于对方当前用的是 GDI / DXGI 还是镜像驱动。
- PrintWindow(PW_RENDERFULLCONTENT)。让窗口自己重绘一遍，等于绕开 DWM 的排除逻辑，部分版本上仍返回黑块，但不能依赖。
- 硬件采集卡、手机拍屏、虚拟机直通。
- 独占全屏 Direct3D，绕过 DWM 合成。
- DWM 未启用（Win7 经典主题等）时 WDA 不生效。
- per-pixel-alpha 的分层窗口（UpdateLayeredWindow）。SetWindowDisplayAffinity 会直接失败并返回 ERROR_NOT_ENOUGH_MEMORY，程序自己的主窗体就是这种窗口，所以它对自己用的是临时摘掉 WS_EX_LAYERED 的老技巧。
- Win11 上个别浏览器主窗口有公开案例报告 SetWindowDisplayAffinity 返回 8 导致设不上（本机 Win11 26200 实测 Edge 正常）。遇到时可开 JYB_INJECT_LOG 看失败步骤。

替换画面的额外限制：只覆盖走 BitBlt / DXGI Desktop Duplication 的抓屏路径；只替换受保护窗口的区域，桌面与未保护窗口仍是真实画面。

风险：进程注入行为可能被部分 EDR / 杀软启发式拦截，被拦时 DLL 路径失败会回落到 shellcode；程序会主动跳过 explorer.exe、dwm.exe、cmd.exe、conhost.exe 等系统进程，避免打崩桌面。

## 验证与证据

- `docs/evidence/`：旧版窗口重建后失效、新版重建后仍被排除、真实 Edge 窗口被排除的抓屏对比。
- `docs/evidence/05-亲和性存活矩阵-原始输出.txt`：亲和性在隐藏 / 全屏 / 改分辨率 / 重建后的存活矩阵原始输出。
- `docs/fullscreen-implementation-report.md`：全屏显示模式/范围状态机的实现与验证报告、已覆盖测试项及待双屏环境补测的真实录屏矩阵。

**1.2.4 已发布状态与验收限制（2026-12-30 已推送 friends/x64 热更新）**：本轮执行了版本号升级、Release x64 构建、签名清单生成与服务器发布，并用客户端更新接口核对 `/update/check` 返回 1.2.4 清单、`/update/download` 下载内容与清单 SHA-256/大小一致；另运行 main/safety/tray/update 四套 x64 与 x86 定向回归（各 165 项检查 0 失败）。`_jyb_124_logs/integration_x64_verify.log` 记录的 x64 五套共 2147 项检查 0 失败（ui 1703、tray 38、guard 93、safety 32、visual 281）属于**历史日志复核，交接轮次未重跑**，且布局检查仅覆盖 96 DPI。停止失败与重试目前只有测试桩/模拟时钟覆盖，真实工作线程、真机操作与录制效果、150% 缩放、双屏、堆泄漏、x86 全量回归、双架构构建复验与真实桌面体验包均未验收；全屏 F01–F08 真实录制矩阵仍为待验证/阻塞。不得把模拟测试或历史日志写成真机通过，详见[验收记录](../docs/1.2.4-implementation-report.md)。

开发期使用的探针（`reset_probe.c`、`recreate_target.c`、`shot.ps1`）未随本仓库分发；
修改注入策略前，建议按上面的矩阵重新复跑。

## 仓库结构

| 路径 | 作用 |
|---|---|
| `NoMoreCapture-main/NoMoreCapture/` | 宿主 exe：窗口、控制面板、guard 对账、注入、诊断层 |
| `NoMoreCapture-main/payload/` | 注入载荷 DLL，以及宿主/载荷共享的管道协议 |
| `server/jyb-ingest/` | 诊断日志接收服务（Node + Postgres，可部署到任意容器/PaaS） |
| `tools/jyb-report.py` | 命令行拉取诊断报告（汇总 / 时间线 / 原始 JSON） |
| `docs/evidence/` | 亲和性存活矩阵与抓屏对比证据 |

## 来源与声明

开发者：Bad_Dream_UwU（原作者）

本项目基于 https://github.com/lilith-is-all-you-need/NoMoreCapture 修改而来

由银鱼分发，仅限个人使用，如有侵权请联系删除。

免责声明：本项目仅供 C 语言系统编程、Windows 内部机制与逆向工程的学习、研究与交流使用。请遵守当地法律法规与你所在组织的制度，请勿用于考试作弊、规避企业监管或其他非法用途。开发者对因使用本软件造成的任何直接或间接后果不承担连带责任。
