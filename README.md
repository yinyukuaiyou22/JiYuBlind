# JiYuBlind

JiYuBlind 是一个纯 C 编写的 Windows 窗口隐私保护工具：用户从窗口列表中选择要保护的目标窗口，程序通过窗口显示亲和性（`SetWindowDisplayAffinity`）让目标窗口内容不出现在截图、录屏或屏幕共享画面中；同时提供控制面板、托盘、开机自启、诊断日志与签名热更新。

当前版本：**1.2.4**（2026-12-30，friends / x64 热更新已发布）。

> 说明：本文档与项目中的“已应用/已停止”描述均指程序收到的操作结果；实际画面是否被捕获取决于目标窗口和录制方式。当前版本的真实录制矩阵、150% DPI、双屏、停止失败真实工作线程等仍属于未完成验收项，详见 [`docs/1.2.4-implementation-report.md`](docs/1.2.4-implementation-report.md)。

## 主要功能

- **多窗口并行保护**：可连续把多个窗口加入保护名单；选中已保护窗口可单独取消，托盘/悬浮窗“停止保护”停止全部。
- **窗口状态与范围提示**：面板分两行显示“当前选中窗口结果”和“名单汇总或下一步”；托盘显示全局计数；区分已应用、处理中、失败。
- **全屏范围检测**：识别原窗口全屏、其他窗口全屏、全屏待确认和原窗口关闭，减少无关全屏打扰，不自动加入或应用新窗口。
- **后台静默驻留**：支持 `--background`、`--tray`、`--minimized`、`--silent`、`--hidden` 及隐藏/最小化/不激活启动；后台或非交互环境下不显示悬浮窗与控制面板、不抢占前台。重复后台启动只静默通知已有实例。
- **开机自启与热更新**：自启动命令带 `--background`；更新助手及替换后的新版本会保留后台模式；更新包使用 ECDSA P-256 清单签名，SHA-256 与大小校验通过后下载，下次启动生效。
- **诊断与隐私**：本地结构化日志；诊断包上传前按白名单重建字段，默认排除窗口标题、路径、用户名和未知字段；上传失败不推进进度。
- **偏好设置**：开机自启、保护时防睡眠、自动诊断上传间隔、悬浮窗背景与缩放，配置以临时副本原子保存并支持回滚。

## 运行与使用

系统要求：64 位 Windows 10 / 11。使用 x64 版本保护 64 位目标窗口（x86 版本无法保护 64 位进程）。

1. 运行 `JiYuBlind.exe`，托盘出现图标，控制面板自动打开。
2. 在窗口列表中选择目标窗口，点击“应用”加入保护名单；可继续选择其他窗口并点击“应用”。
3. 选中已保护窗口再次点击“取消保护”只移除该窗口；托盘或悬浮窗菜单“停止保护”停止全部。
4. 可在“偏好设置”调整开机自启、诊断上传间隔、悬浮窗背景与缩放。

后台启动示例：

```bat
JiYuBlind.exe --background
```

后台模式下窗口保持隐藏，程序仍正常初始化配置、保护逻辑、更新与诊断；若通知区域不可用，后台进程会继续隐藏运行。

### 配置

配置文件为 exe 同目录的 `JiYuBlind.ini`。发布包中的 ini 只包含客户端所需配置；管理端读取密钥与发布密钥不会写入客户端或提交到仓库。

- `[Telemetry] Mode`：`0` 仅本地日志；`1` 只上传警告/错误与会话汇总；`2` 全量上传。
- `[Update] Enabled`：是否启用更新检查；`Channel`、`Url`、`Key` 由分发配置提供。

详细配置项、实现说明与历史变更见 [`NoMoreCapture-main/README.md`](NoMoreCapture-main/README.md) 和 [`NoMoreCapture-main/CHANGELOG.md`](NoMoreCapture-main/CHANGELOG.md)。

## 构建

工具链要求：Visual Studio 的 C 工具链与 MSBuild（工程包含 x64/Win32 的 Release 配置，静态 CRT `/MT`，单文件 exe）。本机以 `v143` 工具集验证过 1.2.4 的 Release x64 构建。

```powershell
cd NoMoreCapture-main
msbuild NoMoreCapture\NoMoreCapture.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m
```

产物：

```text
NoMoreCapture-main/NoMoreCapture/x64/Release/JiYuBlind.exe
```

载荷 DLL 由主工程的构建目标自动编译并嵌入宿主 exe，不需要手动先编 DLL。代码签名环境变量与误报治理见 [`NoMoreCapture-main/README.md`](NoMoreCapture-main/README.md)。

## 测试

测试位于 `tests/`，默认使用隔离临时目录、进程内桩和模拟 HTTP 服务，不会在真实桌面执行录屏或注入验证：

```powershell
# 定向回归（本轮 1.2.4 最终改动实际运行 x64 / x86 各 165 项检查，0 失败）
py -3 tests/run_tests.py main safety tray update --arch x64 --keep
py -3 tests/run_tests.py main safety tray update --arch x86 --keep

# 查看可用套件与运行器说明
py -3 tests/run_tests.py --help
```

测试口径、隔离脚本与历史日志说明见 [`tests/README.md`](tests/README.md)。

## 更新与发布

客户端从更新服务的 `/update/check` 拉取 `friends` 通道、`x64` 架构的签名清单，校验 ECDSA P-256 签名、版本、大小与 SHA-256 后，从 `/update/download` 下载并暂存；下次启动最早阶段由 `--apply-update` 助手完成替换，失败会恢复旧版并跳过失败版本。

维护者发布流程：

```powershell
# 生成签名清单（需要本地 .release-keys/private.pem，私钥不提交）
node tools/jyb-release.js sign `
  --exe <path>\JiYuBlind.exe `
  --version 1.2.4 --channel friends --arch x64 `
  --key .release-keys/private.pem `
  --out-dir .release/jyb-1.2.4-x64

# 发布到更新服务器（JYB_ADMIN_KEY 仅从本机环境读取）
node tools/jyb-release.js publish `
  --release-dir .release/jyb-1.2.4-x64 `
  --exe <path>\JiYuBlind.exe --base https://jyb-ingest.enzonic.dev
```

服务端接口与部署说明见 [`server/jyb-ingest/README.md`](server/jyb-ingest/README.md)。

## 目录结构

```text
NoMoreCapture-main/
  NoMoreCapture/      宿主程序（窗口、面板、托盘、守护、安全、热更新、诊断）
  payload/            注入载荷 DLL 源码与版本资源
  README.md           详细实现、配置与编译说明
  CHANGELOG.md        版本变更记录
server/jyb-ingest/    诊断接收、签名热更新与报告服务
tests/                回归测试与隔离测试运行器
tools/                发布签名与诊断报告工具
docs/                 实施与验证记录、术语上下文
CONTEXT.md            保护名单、全屏范围与状态术语约定
```

## 当前验证状态

- 已实际完成：1.2.4 版本号升级、Release x64 构建、签名清单生成与 `friends/x64` 更新发布；客户端更新接口已核对清单与下载包 SHA-256/大小一致；`main/safety/tray/update` 四套定向回归在 x64 与 x86 各 165 项检查 0 失败。
- 仍待验证：真实桌面/录制方式的效果矩阵、150% 与其它 DPI 缩放、双屏、停止失败与重试的真实工作线程、x86 全量回归、双架构构建复验。
- 详细记录：[`docs/1.2.4-implementation-report.md`](docs/1.2.4-implementation-report.md)、[`docs/fullscreen-implementation-report.md`](docs/fullscreen-implementation-report.md)。

## 仓库

<https://github.com/yinyukuaiyou22/JiYuBlind>
