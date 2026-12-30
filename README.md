# JiYuBlind

JiYuBlind 是一个用纯 C 编写的 Windows 窗口隐私保护工具。选择要保护的窗口后，通过窗口显示亲和性（`SetWindowDisplayAffinity`）阻止该窗口内容被截图、录屏或屏幕共享获取。

## 功能

- 支持同时保护多个窗口，可单独取消或全部停止
- 支持托盘运行、开机自启和后台静默启动
- 提供状态提示、全屏范围提醒、偏好设置、诊断日志与签名热更新

## 使用

从 [Releases](https://github.com/yinyukuaiyou22/JiYuBlind/releases) 下载 x64 版本，解压后运行 `JiYuBlind.exe`，在控制面板中选择窗口并点击“应用”。

> 实际保护效果取决于目标窗口和录制方式，项目仍在持续测试中。
