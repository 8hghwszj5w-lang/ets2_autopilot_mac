# RoutePilot · 欧卡 2 macOS 路线驾驶辅助

实验版，仅供单机游戏。先人工示范，再按实时位置和朝向跟踪同一条路线，控制方向、油门和刹车。**不会读取 GPS 路线、识别车辆或信号灯，也不会自动停车。** 请全程看路，在岔路、车流和终点前提前接管。

## 安装

适配 Steam 原生 Mac 版 x86_64 游戏，Apple 芯片通过 Rosetta 运行。已按欧卡 2 1.62.3.3s 的输入映射构建，通过离线模拟和动态库加载测试，尚未在游戏内实测。

1. 退出游戏。Steam → 欧卡 2 → 管理 → 浏览本地文件。右键 `Euro Truck Simulator 2.app` → 显示包内容。
2. 将解压后的 `RoutePilot.dylib` 放入 `Contents/MacOS/plugins/`，没有 `plugins` 就新建。不要放在模组目录。安装会在应用包内新增文件；更新或验证游戏后可能需重装。卸载时退出游戏并移除该动态库。
3. 启动游戏，若弹出 SDK 插件提示，确认加载。检查 `~/Library/Application Support/Euro Truck Simulator 2/game.log.txt`，应同时出现 `[RoutePilot] Telemetry ready` 和 `[RoutePilot] Input ready`。若缺少其一，请勿试车。无需辅助功能、录屏权限或改键。

## 第一次试车

选空旷平直路段，用自动挡，先在起点存档。组合键同时按住约半秒后全部松开。

| 操作 | 按键 | 提示音 |
| --- | --- | --- |
| 开始录制，手动向前驾驶至少 40 米，建议 200 米 | Control + Shift | Tink |
| 结束并替换上一条路线 | 再按 Control + Shift | Glass |
| 读回起点存档，沿原方向开到 15–25 km/h，松开方向和踏板，关闭定速巡航后启用 | Option + Shift | Ping |
| **立即交还控制，或放弃未保存的录制** | **按 Command** | Basso |

默认关闭。明显的转向或踏板干预、手刹、暂停、切出游戏、遥测中断、偏离路线和接近终点都会解除控制，不会自动恢复。解除后车辆会滑行，**需自己刹车**。低音也表示启用或保存失败。录制过程中请勿暂停或倒车。

最高目标速度为 72 km/h，还受示范速度、有效限速和弯道约束，不保证不超速。仅本地保存一条路线：`~/Library/Application Support/ETS2RoutePilot/route-v1.bin`。不记录停车时长，不支持倒车、换道决策或避障。

## 从源码构建

安装 Xcode Command Line Tools 后在项目目录运行 `make test`；首次自动下载并校验 [SCS SDK 1.14](https://download.eurotrucksimulator2.com/scs_sdk_1_14.zip)。`make install` 可安装到默认 Steam 目录，其他位置用 `make install GAME="游戏所在目录"`。`make package` 生成离线安装包。不要在已安装同名插件时重复放置副本。
