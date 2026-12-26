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

<img src="assets/clips/pixel-9-pro-xl-angry-birds.webp" width="640" alt="Pixel 9 Pro XL 上以 60 fps 在 Throwback32 中运行的 Angry Birds">

Pixel 9 Pro XL 上的 Angry Birds（愤怒的小鸟）。由脚本在租用的手机上操作。

<img src="assets/clips/oneplus-13-subway-surfers.webp" width="270" alt="OnePlus 13 上以 60 fps 在 Throwback32 中运行的 Subway Surfers，带帧时间图">

OnePlus 13 上的 Subway Surfers（地铁跑酷），真人操作。图表显示帧时间。

<img src="assets/clips/oneplus-13-helix-jump.webp" width="270" alt="OnePlus 13 上以 60 fps 在 Throwback32 中运行的 Helix Jump，带帧时间图">

OnePlus 13 上的 Helix Jump：先是首次启动和第二次启动的并排对比（2.5 倍速），然后是实际速度的游戏画面。由电脑上的脚本操作。

</div>

为了减小文件，这里的动图只有 20 到 24 fps。画面里的 fps 数字是游戏在手机上的实际速度。

## 目前可运行

下面的表格来自 2026 年 11 月在 OnePlus 13（Android 16）上用旧的 32 位 APK 做的测试。

### 在 Pixel 9 Pro XL 上

这款手机使用 Tensor G4 芯片和 Android 15，系统不提供任何 32 位支持。
2026 年 12 月我们用比 0.1.3 更新的构建在上面测试了一个游戏。

| 游戏 | 测试内容 | FPS | 第一帧 |
|---|---|---|---|
| Angry Birds 8.0.3（愤怒的小鸟） | 通过 1-1 和 1-2 关，6 分钟，没有崩溃 | 平均 58 | 启动后 5.5 秒 |

### 第二次启动

Throwback32 会保存翻译好的代码，下次启动要做的事就更少。OnePlus 13 上的 Helix Jump：

| | 第一次启动 | 第二次启动 |
|---|---|---|
| 第一帧 | 16.1 秒 | 11.5 秒 |
| 翻译用时 | 15.6 秒 | 0.1 秒 |

### 能玩一小时

测试在每个游戏里连续点击操作 60 分钟，都没有崩溃。

| 游戏/应用 | 到达 | FPS |
|---|---|---|
| Helix Jump | 游戏中 | 56 |
| Hill Climb Racing（登山赛车） | 游戏中 | 60 |
| PPSSPP（PSP 模拟器） | 运行 PSP 演示 | 60 |
| Stack Ball | 游戏中 | 60 |
| Subway Surfers（地铁跑酷） | 游戏中 | 60 |

### 能打开到菜单或登录

测试把每个应用打开 90 秒，只点击安全的首次运行按钮，不登录，也不玩。

| 游戏/应用 | 到达 |
|---|---|
| Adobe Acrobat Reader | 登录画面 |
| Angry Birds（愤怒的小鸟） | 关卡中，带“玩法说明”提示框 |
| Angry Birds Go 1.0.1（愤怒的小鸟 GO） | 比赛中，需添加数据文件并打开**离线游玩** |
| Angry Birds Rio（愤怒的小鸟 里约） | 主菜单 |
| Angry Birds Star Wars（愤怒的小鸟 星球大战） | 主菜单 |
| Asphalt 8: Airborne（狂野飙车 8） | 比赛中，需打开**离线游玩** |
| Batman: Arkham Origins（蝙蝠侠：阿卡姆起源） | 新手教程中，需添加数据文件并打开**离线游玩** |
| Candy Crush Saga | 主菜单 |
| Candy Crush Soda Saga | 主菜单 |
| Chrome | 欢迎画面 |
| Create Your Frisk | 战斗中，带模组 |
| Dropbox | 注册画面 |
| Epic Citadel | 小镇中，需添加数据文件 |
| ES File Explorer（ES 文件浏览器） | 文件列表 |
| Facebook | 登录 |
| Facebook Lite | 登录 |
| Firefox | 欢迎画面 |
| Flappy Bird | 主菜单 |
| Fruit Ninja（水果忍者） | 主菜单，带“更新”提示框 |
| Geometry Dash Lite | 主菜单 |
| Good Pizza, Great Pizza | 标题画面 |
| Granny | 主菜单 |
| Hungry Shark Evolution（饥饿鲨：进化） | 标题画面 |
| Instagram | 登录 |
| Jetpack Joyride（疯狂喷气机） | 标题画面，带“更新”提示框 |
| Messenger | 登录 |
| Minion Rush（神偷奶爸：小黄人快跑） | 游戏中（过场动画） |
| MX Player | 文件列表 |
| My Talking Tom（会说话的汤姆猫） | 年龄画面 |
| Opera Mini | 设置画面 |
| PicsArt | 探索页 |
| Pixel Gun 3D | 加载画面，90 秒时仍在加载 |
| Plants vs. Zombies 2（植物大战僵尸 2） | 欢迎画面，需添加数据文件 |
| Pokémon GO | 登录画面 |
| Roblox | 登录 |
| Rolling Sky（滚动的天空） | 主菜单，Google Play 服务提示框已关闭 |
| Shadow Fight 2（暗影格斗 2） | 开场动画，90 秒时仍在播放 |
| Shazam | 欢迎画面，带“无法连接”提示框 |
| Skype | 登录画面 |
| Smash Hit | 主菜单 |
| Sonic Dash（索尼克冲刺） | 年龄画面 |
| Soul Knight（元气骑士） | 标题画面。会显示 Google 提示框，但能玩 |
| Speedtest | 欢迎画面，隐私选项 |
| Stack | 游戏中 |
| Telegram | 欢迎画面 |
| Temple Run（神庙逃亡） | 主菜单 |
| Temple Run 2（神庙逃亡 2） | 主菜单 |
| The Blockheads | 世界中。可以挖掘，重新启动后世界还在 |
| TikTok | 视频流，带条款提示框 |
| UC Browser（UC 浏览器） | 条款画面 |
| Vector | 条款画面 |
| Viber | 手机号画面 |
| VLC | 播放视频 |

### 暂不可用

| 游戏/应用 | 到达 |
|---|---|
| Angry Birds Go 2.9.1（愤怒的小鸟 GO） | 关闭并回到游戏列表 |
| Clash of Clans（部落冲突） | 黑屏上的“有可用更新”提示框 |
| FIFA Mobile | 黑屏上的“无网络”提示框 |
| Netflix | “无法连接 Netflix 服务”提示框，然后关闭 |
| WhatsApp | “手机日期不准确”提示框 |
| YouTube | 无法运行：需要 Google，请用 root 模块 |

### 深入测试

第二份清单共 43 项，在每个应用里做一件真实的事：玩一关、播放一个文件、运行 JIT。
43 项中通过 38 项。其中的应用如下：

| 游戏/应用 | 测试内容 | 结果 |
|---|---|---|
| Apple Flinger | 弹射并得分 | 通过 |
| Cops N Robbers（Unity，Mono） | 玩一个 3D 关卡 | 通过 |
| Firefox 144 | 运行 JIT 和 WebAssembly 测试页 | 通过 |
| Firefox 144 | 故意让一个标签页崩溃 | 部分：浏览器继续运行，页面保持灰色 |
| Flick It | 把冰球弹过桌面 | 通过 |
| GreenAddress | 加载它的网页（WebView） | 通过 |
| Minetest | 在 3D 世界里行走 | 通过 |
| OGRE sample browser | 以 60 FPS 运行 3D 示例 | 通过 |
| PPSSPP 1.1.1 和 1.19.3 | 运行 PSP 演示（GLES 和 Vulkan） | 通过 |
| PrBoom | 玩一个 Doom 关卡 | 通过 |
| RetroArch | 用 JIT 运行 PS1 和 N64 演示 | 通过 |
| ShootAR（Unity） | 开着摄像头玩到 Game Over | 部分：摄像头画面是黑的 |
| Spider-Man Unlimited（蜘蛛侠：极限） | 3D 关卡，滑动操作，有声音 | 通过 |
| SuperTuxKart | 赛车 40 分钟，中途关屏再开屏 | 通过 |
| Tiny Wings remake | 山坡滚动，小鸟飞行 | 通过 |
| VLC | 播放测试视频 | 通过 |
| Xmp | 播放音乐，也能在后台带通知播放 | 通过 |

其余各项是自检：JNI、线程、GLES、音频、网络、WebView、存储、触摸、传感器、崩溃处理和
JIT 探测。有两项按设计不通过：游戏运行在 64 位进程中，也没有 Google Play 结算。

试过不在表里的游戏？[告诉我们结果](https://github.com/Khang5687/throwback32/issues/new/choose)。

## 已知问题

- **Asphalt 8（狂野飙车 8）** 的旧服务器没有回应时，会卡在年龄问题之后。请先让它下载完文件，再在详情页面打开**离线游玩**，然后重新启动。
- **Asphalt 8（狂野飙车 8）** 每秒画 30 帧。它的详情页面有一个 **60 fps** 开关，默认关闭：画面更流畅，但比赛会比实际时间慢约 5%，手机也可能更热。
- **Plants vs. Zombies 2（植物大战僵尸 2）** 和 **Epic Citadel** 已无法下载游戏文件。请把 `.obb` 数据文件和 APK 一起添加。
- **Angry Birds Go（愤怒的小鸟 GO）** 1.0.1 联网时会停在“Download failed”：下载到的文件是空的。请添加 `.obb` 数据文件，并打开**离线游玩**。
- **Netflix** 会提示无法连接它的服务，然后关闭。原因还不清楚。
- **Soul Knight（元气骑士）** 第一次启动时会关闭，使用 root 模块时也一样：游戏里的一个附加组件在找它还没有解压的文件。再启动一次就能玩。
- **ShootAR**：游戏能玩，但背后的摄像头画面是黑的。
- **VLC** 第一次播放视频前会黑屏约 2 分钟，因为它在建立手机字体列表。请不要关闭它。之后的视频会马上播放。
- 游戏的原生代码崩溃时，游戏会关闭，但还不会显示崩溃通知或报告。Java 崩溃会显示。
- 不靠 Google 也能运行的游戏：标准 Google Play 服务提示框会关闭，游戏收到诚实的“无 Google”答复。Google 登录和购买不能用。
  Throwback32 不会伪造 Google Play；YouTube 这类应用仍会停在提示框。
- 游戏的第一次启动比之后的启动慢。添加游戏后，只要应用还开着，Throwback32 就会为第一次启动做准备。电量低、手机发热或可用空间不足 1 GB 时会等待，下次打开应用时继续。随时都可以开始玩。
- 已保存的翻译（让游戏下次启动更快）每个游戏最多可占 256 MB，另有一个最多 128 MB、用来节省内存的文件。游戏页面会显示大小，也可以清除。所有游戏合计不超过 1 GB，最久没玩的游戏的先删除。

## 安装

1. 从 [Releases](https://github.com/Khang5687/throwback32/releases) 下载最新 APK。
2. 安装并打开 Throwback32。
3. 点击 **Add game**，选择游戏的 32 位 APK（armeabi-v7a），再点击 **Play**。

需要 Android 12 或更新版本的 arm64 手机。依赖 Google Play 服务的游戏可能无法运行。

## 已 root 的手机：root 模块

在已 root 的 OnePlus 13 上可以省去导入这一步：装上 Throwback32 root 模块后，32 位游戏像普通应用一样安装，
有自己的图标。这是早期预览版。

- 已在 OnePlus 13（OxygenOS 16）上用 KernelSU-Next 测试。
- Magisk 和 APatch：测试版，尚未在真机上测试。
- 其他 Android 14 及以上的手机可以试装，但还没有人试过。安装程序会先询问；如果开机卡住，模块会自动关闭。

从 [Releases](https://github.com/Khang5687/throwback32/releases) 下载模块 zip，在你的 root 管理器中安装。
详细说明、已知问题和卸载方法见 [module/README.md](module/README.md)（英文）。

## 报告问题

游戏崩溃时，Throwback32 会保存一份崩溃报告并显示一条通知。点击通知即可查看报告。
报告离开手机之前，你能看到其中的全部内容，也可以写下你当时在做什么。然后：

- 点击 **Send report**，报告会发到项目的报告列表，不含个人文件或账号信息。你会得到一个报告 ID。
- 或者点击 **Open GitHub issue**，浏览器会打开一个已填好报告的新 issue。
- 或者点击 **Share**，用其他方式发送报告。

在设置中，崩溃报告可以设为每次询问、自动发送或关闭。

每个游戏页面还有 **Does this game work?**：选择 Works、Partly 或 Doesn't work。
这些回答（不含你的备注）会显示在公开的[游戏列表](https://throwback32.netlify.app/works/)上。
每个安装对每个游戏版本只计一次：应用会发送一个它自己生成的随机数（绝不是设备标识），新的回答会替换你之前的回答。

选择 Partly 或 Doesn't work 时，可以勾选 **Add the log**（附上日志），默认不勾选。
它会发送 Throwback32 和游戏在上次运行时写下的最后几行（最多 500 行），并去掉账号名、邮箱地址、电话号码和你自己的文件名。
发送前点击 **Read the log** 可以看到每一行。日志不会出现在公开列表上。

你也可以自己[提交 GitHub issue](https://github.com/Khang5687/throwback32/issues/new/choose)。

构建、许可和致谢见[英文 README](README.md)。

工作原理、文件位置、仓库结构和各部分的来源见 [DEVELOPING.md](DEVELOPING.md)（英文）。

## 许可

Throwback32 采用 GPL-3.0-or-later（`LICENSE`）。armbat 的原始代码仍为
Apache-2.0（`LICENSES/Apache-2.0.txt`、`NOTICE`），为 Throwback32 所做的每一处修改均为
GPL-3.0-or-later。详见 [LICENSING.md](LICENSING.md)。

[English](README.md) · [中文](README.zh.md)
