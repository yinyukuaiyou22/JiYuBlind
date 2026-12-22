# JiYuBlind 回归测试说明

所有测试都在仓库外临时目录编译/运行，不修改真实注册表、开机启动、生产端点或用户安装，也不读写调用者当前目录中的文件。

## 运行

要求：Visual Studio 2022（v143，含 Windows SDK）、Python 3、Node.js（仅 update 测试生成一次性测试签名密钥）。

```bash
py -3 tests/run_tests.py --arch x64     # 全部 x64 回归
py -3 tests/run_tests.py --arch x86     # 全部 Win32 回归
py -3 tests/run_tests.py ui payload guard --arch x64
py -3 tests/run_tests.py config --arch x64 --timeout 120
```

运行器行为：

- 自行定位并调用对应架构的 `vcvars*.bat`；检查其返回码，环境变量名按大小写不敏感方式统一（Windows 环境变量大小写不敏感）。普通终端与已加载 VS 开发环境的终端都可直接运行。
- 开跑前预检 `cl.exe`、`link.exe`、`rc.exe`、`node`；缺失工具只报告名称，不输出整份环境或密钥。
- 每个测试程序使用独立的随机临时目录并显式设置 `cwd`、`TEMP`、`TMP`、`LOCALAPPDATA`；测试内清理只针对自己新建的目录，验证路径归属且不递归进入链接/目录联接。
- 单项编译失败、无法启动（如 `WinError 5`）、超时都被记录并继续其余测试，最终返回非零。
- 汇总输出架构、工具集/MSVC 版本、每套断言数、耗时和四类结果：`passed`、`failed`、`blocked`、`not_run`。
- 结果判定要求退出码为零、恰好一条匹配套件名的汇总、检查数大于零且失败数为零；`tests/test_runner.py` 覆盖正常与异常汇总组合。

测试结果逐项输出 `PASS/FAIL`；构建产物位于临时目录并在结束后删除（`--keep` 保留，日志在构建目录 `run_<arch>.log`）。

可选的界面稳定性运行：先用 `py -3 -B tests/run_tests.py ui --arch x64 --keep` 构建，再在隔离的 `TEMP`/`LOCALAPPDATA` 下执行保留的 `test_ui_x64.exe --soak-minutes 30`；程序先做 500 次打开/刷新/关闭，再分段记录 GDI/USER/私有内存与最大响应时间。

## 测试隔离与防误删验证

```bash
py -3 tests/verify_isolation.py --out E:\_jyb_round2_evidence
```

在隔离的模拟调用目录中创建两份带唯一内容的哨兵 `JiYuBlind.ini`/`NoMoreCapture.ini` 和其他哨兵文件并记录 SHA-256，覆盖正常结束、失败（TEMP 指向文件）、超时（终止 diag 进程）和 x64/x86 双架构并发，以及不经运行器直接启动测试程序。每项结束都确认文件集合、路径与摘要不变。只使用合成文件，不触碰真实用户配置。

## 覆盖的测试程序

| 程序 | 覆盖 |
|---|---|
| `test_config.c` | 全新/旧规则/仅旧名 INI/双 INI/只读 INI、未知键与密钥保留、四偏好原子保存、写入中断、加载钳位；清理仅限自身唯一临时根 |
| `test_ui.c` | 真实对话框资源、空列表/重复标题/超长中文标题/刷新顺序变化/目标关闭/连续重开、选择/刷新/关闭重开、回车与双击不误触发、单窗口应用与取消、面板状态刷新、重名窗口本地区分前缀（应用名/位置/列表编号，操作仍按 HWND）、失效选择清理与焦点保持、选择与操作五态结果分离/托盘提示/迟到通知防护、第五轮六组状态矩阵（处理中提示/取消、异步失败与重试、A 生效时 B 失败及重选 A/C/B、面板与真实 `ID_STOP_PROTECT` 托盘消息停止、停止未确认/失败与重试、目标关闭清选择刷新、快速切换旧刷新信号与旧结果隔离）、第六轮重名窗口完整生命周期（空列表起、同应用/不同应用/同位置/长中文标题、重排刷新、关闭已选与未选、重开同名窗口、无自动操作/无落盘/无本地事件）、重名窗口本地事件/配置/模拟上传隐私核查、偏好校验/取消/错误提示、保存失败后零自启动/诊断重排副作用与重试、主面板与偏好设置真实消息循环 Tab/Shift+Tab/Space/Esc 键盘遍历与焦点可用性、默认初始焦点与关闭重开焦点恢复（含隐藏时焦点位于应用按钮的禁用边界）、偏好设置键盘保存/取消、单次输入按键重放限次（串行无重放 5 次 + 单独焦点丢失恢复 + 持续丢失触发上限，记录首次结果/重放次数/原因）、GDI/USER 句柄稳定；`--soak-minutes N` 执行 500 次打开/刷新/关闭后做 N 分钟交互长测，每 5 分钟记录 GDI/USER/私有内存/工作集/异常/交互次数，并按 show/refresh/select/status/close/cycle 统计中位数、P95、最大值与最慢样本；界面测试在独立 Windows 桌面运行，避免真实桌面焦点干扰 |
| `test_update.c` | 模拟更新服务（隔离测试密钥）：无更新、可更新、超时/离线、服务端拒绝、无效签名、下载失败、pending 校验、手动最终反馈 |
| `test_diag.c` | 模拟诊断上传：增量日志、2xx 才推进 checkpoint、失败/重试文本、手动反馈、间隔 0 停自动上传与重排；诊断上传字段白名单与敏感标记（中文、JSON 转义、超长、损坏行、嵌套字段、混合批次）过滤；512 KiB 包上限与 4 MiB 采集上限边界、整行/最新记录/out_lines 计数 |
| `test_rotation.c` | 包含真实 `telemetry.c` 轮转与 `diag.c` 组包：在隔离 `LOCALAPPDATA` 用虚构事件生成 `telemetry.jsonl` 与 `.1/.2` 多文件（4 MiB 轮转），核对 512 KiB 正文、行数/`out_lines`、最新记录、标题标记为零、网络失败/HTTP 500 不推进 checkpoint、HTTP 200 重试成功；追加面板样式合成日志行，核查既有诊断字段 `img/a/b` 保留而面板附加标题/位置/标签字段不进入模拟上传正文 |
| `test_visual.c` | 真实资源对话框截图（`PrintWindow` 只渲染目标窗口，不含桌面内容）；输出到 `%JYB_SHOT_DIR%`；测量所有可见子控件边界、文字是否截断（含多行状态框换行测量）、键盘焦点归属与底栏越界；含第四轮重名窗口区分截图与第五轮处理中/切换失败/停止重开状态截图 |
| `test_tray.c` | 托盘双击/菜单命令、单次左键延迟菜单与双击抑制（真实定时器 + 模拟菜单弹出）、重复实例提示、真实窗口消息分派 `ID_STOP_PROTECT`（确认已停止、迟到旧状态不复活、重复命令只停止一次）、退出确认、销毁后晚到通知；不注入真实鼠标 |
| `test_safety.c` | 模拟互斥量与注册表：单实例广播、开机自启幂等/失败、退出确认、看门狗提醒 |
| `test_init.c` | 真实背景图/缺失路径回退、rebuild 事务与旧值恢复、预览失败提示 |
| `test_main.c` | 启动顺序：更新助手/重复启动/pending 提前退出，`guard.lock` 初始化先于配置、清理后释放 |
| `test_net.c` | 本机 HTTP 模拟服务：query 保留、X-JYB-Sig、POST、响应体上限、非 localhost HTTP 拒绝、禁重定向、超时/离线 |
| `test_payload.c` | 载荷单窗口守护：只设置/守护目标 HWND，同进程切换恢复旧目标，撤销后守护线程退出 |
| `test_guard.c` | 宿主单窗口状态：应用/切换/跨进程释放/失败状态/目标关闭/撤销/退出同步释放；旧全局与白名单自动恢复保持禁用 |

## 诊断上传字段白名单

上传正文由 `diag.c` 重新解析每行日志并只重建白名单字段，绝不回退发送原始行。允许字段与 `server/jyb-ingest/server.js` 现有 schema 一致：

- 字符串：`t`(40) 时间、`sid`(64) 会话、`ver`(32) 版本、`os`(32) 系统版本、`arch`(8) 架构、`comp`(4) 组件、`ev`(40) 标准事件名（小写字母/数字/`._-`）、`img`(80) 无路径分隔符的程序名。
- 整数：`lvl`、`pid`、`a`、`b`、`c`、`code`、`addr`（错误码/计数/崩溃信息）。
- 默认排除：`msg` 自由文本、图片/文件路径、窗口标题、账号、令牌与所有未知字段；嵌套对象/数组只做语法跳过不转发；格式错误、超长字段或超过 8192 字节的行整行丢弃，不重试也不推进失败标记。

## 多 DPI 界面证据采集

```bash
py -3 tests/collect_visual_evidence.py --out E:\_jyb_round2_evidence\visual
```

- 编译 `tests/dpi_scale.c`（基于 `DisplayConfigGetDeviceInfo/SetDeviceInfo` 的 DPI 缩放设置）与 `test_visual.c`，依次设置 100%/125%/150%/200%。
- 每次设置后用新的 per-monitor-aware 进程核对实际 `GetDpiForSystem()`；运行真实窗口/偏好对话框，以虚构标题截图（每种场景一张 BMP）。
- 记录每张图的实际 DPI、系统版本、桌面工作区、场景、客户端尺寸与文字/焦点检查结果到 `visual_evidence_manifest.json`，并在 finally 中恢复原始缩放。
- 当前 1920×1080 环境的 DisplayConfig 最大支持 175%，请求 200% 会被 OS 限制为 168 DPI；脚本将其标为 `blocked_unsupported`（未测/阻塞），不会用同图缩放或伪造标签充当 200% 证据。

## 应用构建（隔离副本）

```bash
py -3 tests/build_app.py --platform both --toolset v143 --workdir E:\_jyb_build_verify --keep
```

- 仅复制源码到隔离目录，不打签名、不发布；嵌套 payload 工程同样以 v143 构建。
- 当前验证环境：Windows 11 10.0.26300 x64，MSVC 14.44.35207（v143），Windows SDK 10.0.22621.0；原工程默认 v145 未安装，未验证。
- 构建告警：Win32 全新构建时 payload 的 `LNK4070`（.def 中 /OUT 与目标名不同），无编译警告。

## 配置样本

`tests/sample.ini` 为不含真实地址/密钥的配置样本（UTF-16 LE 可用 Windows INI 工具读取）。旧的全局/白名单/老板键/替身键只保留在磁盘，程序启动不会恢复执行。

## 交付边界

`tests/` 只保留测试源码、运行/采集脚本和本说明；不包含 `__pycache__`、构建产物、日志、密钥、个人配置或截图证据（证据由脚本输出到仓库外目录）。
