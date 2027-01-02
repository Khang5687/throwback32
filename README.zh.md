<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/icon-dark.png">
  <img src="assets/icon.png" width="80" alt="Throwback32 图标">
</picture>

# Throwback32

[![Releases](https://img.shields.io/github/v/release/Khang5687/throwback32?style=for-the-badge&color=111111&label=Releases)](https://github.com/Khang5687/throwback32/releases)
[![Report a bug](https://img.shields.io/github/issues/Khang5687/throwback32?style=for-the-badge&color=111111&label=Report%20a%20bug)](https://github.com/Khang5687/throwback32/issues/new/choose)
[![XDA thread](https://img.shields.io/badge/XDA-thread-111111?style=for-the-badge)](https://xdaforums.com/t/app-12-open-source-root-throwback32-run-old-32-bit-games-on-64-bit-only-phones.4812514/)
[![License](https://img.shields.io/badge/License-GPL--3.0--or--later-111111?style=for-the-badge)](LICENSING.md)

**在只支持 64 位的新手机上玩旧的 32 位 Android 游戏，无需 root。**

</div>

新手机（Pixel 7 及以后、OnePlus 13 等）已无法运行只有 32 位的 Android 应用。
Throwback32 是一个应用，可以让它们照常运行：把 32 位 APK 导入 Throwback32，
再从这里启动。它在运行时把 32 位 ARM 代码翻译为 64 位，无需 root。它基于
dima-xd 的 [armbat](https://github.com/dima-xd/armbat) 和
[Dynarmic](https://github.com/azahar-emu/dynarmic) JIT。

这是早期预览版。很多游戏能运行，也有很多还不行。欢迎反馈。

<div align="center">

OnePlus 13 上的 Defenders & Dragons，使用 0.1.9 版本

https://github.com/user-attachments/assets/f0296bbb-b179-486b-96f3-bc6c1507a0f4

OnePlus 13 上的 Asphalt 8（狂野飙车 8），已打开 60 fps 开关

https://github.com/user-attachments/assets/1952f059-5309-4ae9-9d2a-999fab46ed12

Pixel 9 Pro XL 上的 Angry Birds（愤怒的小鸟）

https://github.com/user-attachments/assets/51d7fffa-e1db-461b-be3a-be5101309de9

OnePlus 13 上的 Subway Surfers（地铁跑酷，使用 root 模块）

https://github.com/user-attachments/assets/7f2a17b2-32e2-43d8-8c1d-270d38f52c0a

OnePlus 13 上的 Hill Climb Racing（使用 root 模块）

https://github.com/user-attachments/assets/bc85661f-04cd-4260-b691-3bb71ebdc355

</div>

## 安装

1. 从 [Releases](https://github.com/Khang5687/throwback32/releases) 下载最新 APK。
2. 安装并打开 Throwback32。
3. 点击 **Add game**，选择游戏的 32 位 APK（armeabi-v7a），再点击 **Play**。

分步说明：[如何运行 32 位游戏](https://throwback32.netlify.app/zh/how-to-run-32-bit-games/)。

需要 Android 12 或更新版本的 arm64 手机。依赖 Google Play 服务的游戏可能无法运行。

## 目前可运行

测试在 OnePlus 13 上对下面每个游戏连续点击操作 60 分钟，都没有崩溃。

| 游戏/应用 | 到达 | FPS |
|---|---|---|
| Helix Jump | 游戏中 | 56 |
| Hill Climb Racing（登山赛车） | 游戏中 | 60 |
| PPSSPP（PSP 模拟器） | 运行 PSP 演示 | 60 |
| Stack Ball | 游戏中 | 60 |
| Subway Surfers（地铁跑酷） | 游戏中 | 60 |

- **我们测试过的全部应用和游戏**：[GAMES.zh.md](GAMES.zh.md)，约 60 个，并注明哪些需要数据文件或**离线游玩**。
- **玩家的反馈**：网站上的[游戏列表](https://throwback32.netlify.app/zh/works/)。

试过不在表里的游戏？[告诉我们结果](https://github.com/Khang5687/throwback32/issues/new?template=game_report.yml)。

## 已知问题

- 不靠 Google 也能运行的游戏：标准 Google Play 服务提示框会关闭，游戏收到诚实的“无 Google”答复。Google 登录和购买不能用。
  Throwback32 不会伪造 Google Play；YouTube 这类应用仍会停在提示框。
- 游戏的第一次启动（更新后的第一次启动也一样）比之后的启动慢。添加游戏后，只要应用还开着，Throwback32 就会为第一次启动做准备。电量低、手机发热或可用空间不足 1 GB 时会等待，下次打开应用时继续。随时都可以开始玩。
- 已保存的翻译（让游戏下次启动更快）每个游戏最多可占 256 MB，另有一个最多 128 MB、用来节省内存的文件。游戏页面会显示大小，也可以清除。所有游戏合计不超过 1 GB，最久没玩的游戏的先删除。

只涉及单个游戏的问题（例如 Asphalt 8 或 VLC）见 [GAMES.zh.md](GAMES.zh.md#单个游戏的问题)。

## 已 root 的手机：root 模块

在已 root 的 OnePlus 13 上可以省去导入这一步：装上 Throwback32 root 模块后，32 位游戏像普通应用一样安装，
有自己的图标。这是早期预览版。

- 已在 OnePlus 13（OxygenOS 16）上用 KernelSU-Next 测试。
- Magisk 和 APatch：测试版，尚未在真机上测试。
- 其他 Android 14 及以上的手机可以试装，但还没有人试过。安装程序会先询问；如果开机卡住，模块会自动关闭。

从 [Releases](https://github.com/Khang5687/throwback32/releases) 下载模块 zip，在你的 root 管理器中安装。
详细说明、已知问题和卸载方法见 [module/README.md](module/README.md)（英文）。

## 报告问题

游戏崩溃时，Throwback32 会显示一条通知。点击通知查看报告，然后可以发送报告、用它打开 GitHub issue，或者分享它。
除非你在设置中打开自动发送，否则在你看过之前，报告不会离开手机。报告不含个人文件或账号信息。

应用每天从 GitHub 下载一次已修复游戏的小清单；GitHub 会统计下载次数，我们借此大致知道有多少手机在使用本应用，应用不会发送姓名、任何标识或游戏信息。
在设置中关闭 **Check for updates** 就会停止下载，但你勾选的游戏还在等待修复时除外。

每个游戏页面还有 **Does this game work?**。你的回答（不含备注）会显示在公开的游戏列表上。
每个安装对每个游戏版本只计一次，使用应用自己生成的随机数，绝不是设备标识。

选择 Partly 或 Doesn't work 时，可以勾选 **Add the log**（附上日志），默认不勾选。
它会发送游戏上次运行的最后几行（最多 500 行），并去掉账号名、邮箱地址、电话号码和你自己的文件名。
发送前点击 **Read the log** 可以看到每一行。日志不会出现在公开列表上。

发送报告后可以勾选 **Tell me when this game is fixed**（这个游戏修好后通知我）。
应用在手机上比对上述清单，修复发布后会发通知；没有通知权限时，会在主屏幕上显示一行提示。

你也可以[提交 GitHub issue](https://github.com/Khang5687/throwback32/issues/new/choose)。
安全问题见 [SECURITY.md](SECURITY.md)（英文）。

## 构建和贡献

构建、测试、工作原理和各部分的来源见 [DEVELOPING.md](DEVELOPING.md#build)（英文）。
提交 pull request 之前请看 [CONTRIBUTING.md](CONTRIBUTING.md)（英文）。致谢见[英文 README](README.md#credits)。感谢 [@CoolestEnoch](https://github.com/CoolestEnoch) 为 0.1.9 修复横屏键盘和宽屏，并测试 Minecraft PE（[pull request 2](https://github.com/Khang5687/throwback32/pull/2)）。

## 许可

Throwback32 采用 GPL-3.0-or-later（`LICENSE`）。armbat 的原始代码仍为
Apache-2.0（`LICENSES/Apache-2.0.txt`、`NOTICE`），为 Throwback32 所做的每一处修改均为
GPL-3.0-or-later。详见 [LICENSING.md](LICENSING.md)。

[English](README.md) · [中文](README.zh.md)
