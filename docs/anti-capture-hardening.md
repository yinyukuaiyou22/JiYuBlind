# 防录屏加固开发记录（测试中，未发布）

日期：2026-12-30。对应工作区未提交修改的一部分；当前版本仍未发布、未验收、未打包。

## 本轮改动（`NoMoreCapture-main/payload/payload.c`，`tests/test_payload.c`）

1. **亲和性设置后读回校验**：`SetWindowDisplayAffinity` 返回成功不再直接算成功，必须 `GetWindowDisplayAffinity` 读回与目标值一致；读回不一致按失败记录内部错误码 `0xE0000005`（`JYB_ERR_VERIFY_FAIL`）。
2. **错误 8 分层窗口兜底**：`SetWindowDisplayAffinity` 返回错误 8（`ERROR_NOT_ENOUGH_MEMORY`）且窗口带 `WS_EX_LAYERED` 时，短暂清除 `WS_EX_LAYERED` 设置亲和性，恢复原样式后再次读回确认亲和性仍保留；失败时确保原样式已恢复并按原错误上报。
3. **缩短防篡改修复周期**：载荷守护线程对已登记目标的纯等待周期 `JYB_SWEEP_MS` 从 1000ms 收紧到 100ms，`JYB_MIN_GAP_MS` 从 150ms 调整为 50ms。目标仍只限用户选中的 HWND，不扩散到同进程其他窗口。
4. **测试**：`tests/test_payload.c` 新增“被改回 `WDA_NONE` 后 800ms 内修复”和“逐像素分层窗口（`UpdateLayeredWindow`）保护、保持、释放”检查。

## 已验证（实际运行）

- `py -3 tests/run_tests.py payload --arch x64 --keep` → PASS，39 checks，0 failed，日志 `C:\Users\dell\AppData\Local\Temp\jyb_tests_x64_qpt5cp3x\run_x64.log`。
- `py -3 tests/run_tests.py payload --arch x86 --keep` → PASS，39 checks，0 failed，日志 `C:\Users\dell\AppData\Local\Temp\jyb_tests_x86_xivrpg7p\run_x86.log`。
- 本机（Windows 11 26300）自建测试窗口探测：
  - 未设 WDA 前，`PrintWindow`（0/1/2）、屏幕 `BitBlt`、跨进程 `GetWindowDC` 都能读到测试窗口的红色内容。
  - 设 `WDA_EXCLUDEFROMCAPTURE` 后：`PrintWindow(2)`（`PW_RENDERFULLCONTENT`）为黑色；`PrintWindow(0/1)` 返回 TRUE 但目标 DC 未被绘制（预填白色保持不变）；屏幕 `BitBlt` 读到桌面背景；跨进程 `GetWindowDC` 的 `BitBlt` 失败。
  - 同进程内 `GetWindowDC + BitBlt` 仍可读到窗口画面（进程内代码路径，未封堵）。

## 未验证 / 限制

- 未复现“返回错误 8”的分层窗口环境：本机 `UpdateLayeredWindow` 测试窗口直接设置成功；错误 8 兜底分支仅通过代码路径审查，没有真实失败样本。
- 未做真实录屏/截图软件的端到端录制验证；未跑除 payload 外的其他测试套件；未构建、未打包、未发布。
- `WDA_EXCLUDEFROMCAPTURE` 是 DWM 合成层的排除机制，不是 DRM/安全隔离：手机拍屏、采集卡、虚拟机直通、RDP/镜像驱动、内核态采集，以及目标进程内注入代码或图形钩子等路径无法靠本模块保证拦住。
- 真实日志中还存在 `OpenProcess denied`（提升权限的目标进程无法注入）与 `wda_error_8` 降级记录；前者需要以管理员权限运行宿主或降低目标权限，后者需在真实出问题的环境验证本轮兜底是否生效。
