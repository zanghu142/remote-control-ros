# Jetson 开机自启与 AB13X USB Audio

适用于 JetPack 6、Ubuntu 22.04 和 ROS 2 Humble。用平时运行车端和登录桌面的同一个普通用户，在 Jetson 的项目根目录执行以下命令。不要用 `sudo` 运行整个安装脚本。

## 预检

先接好 AB13X。请使用在 Jetson 上从当前分支编译的程序。完整模式还需要按[项目说明](../README.md#31-一键启动)准备 GPU 环境。预检不加载模型或访问相机，不能代替实机验证。若板子曾在启动整车程序时卡死，先保持自启关闭并排查故障。

```bash
# 音频依赖已安装时可跳过
sudo apt install pulseaudio-utils libasound2-plugins

# 预检安装文件、启动参数并设置和核对默认音频，不启动节点
bash jetson_autostart/install.sh --check
```

## 启用自启

预检通过并确认当前版本在板上运行稳定后，再单独执行安装。安装只启用下次开机自启，不会立即启动程序。

```bash
bash jetson_autostart/install.sh
```

只需要 RTC、相机和音频时，在预检和安装命令末尾都加 `--edge-only`。此模式不运行 YOLO，但仍会使用相机和 CUDA。仅设置音频可以执行 `python3 jetson_autostart/start.py --audio-only`。切换模式或移动工作空间后重新安装即可。请保留整个工作空间，包括 [systemd 模板](../src/system/dozer_bringup/systemd/dozer-bringup.service.in)。

若尚未编译或刚从另一分支切换，可在停掉已有车端进程后单独编译，不拉起节点。精简模式可省去最后三个包。

```bash
source /opt/ros/humble/setup.bash
export PATH=/usr/local/cuda/bin:$PATH
MAKEFLAGS=-j1 CMAKE_BUILD_PARALLEL_LEVEL=1 colcon build --executor sequential \
  --symlink-install --packages-up-to dozer_audio dozer_bringup dozer_rtc_edge \
  dozer_radar_sr73f dozer_perception dozer_fusion --cmake-args -DCMAKE_BUILD_TYPE=Release
```

安装器在当前用户的 systemd 配置目录写入并启用 `dozer-bringup.service`，按需使用 sudo 启用 linger 并补充 audio、video 组权限。这样无需登录桌面也能启动。安装不会中断现有程序。车辆处于安全状态且允许中断服务时，执行 `sudo reboot` 验证开机自启。

## 启动行为

- 通过 `pactl` 选择第一张名称或属性含 AB13X 的声卡，优先启用模拟双工模式，选取同一张卡的模拟输出和麦克风，排除监听源。保留当前音量和静音状态。
- Jetson 镜像自带的 `config_gmsl_camera.service` 负责执行 `/opt/camera_init/camera_init.sh`。开机自启会先等待这个系统服务本次启动成功，再启动 ROS，不会重复调用相机初始化脚本。若服务不存在，则保留普通工作空间的原有启动行为。
- **音频就绪后才启动整个车端程序**。找不到声卡、麦克风或音频服务时，启动脚本每隔 10 秒重试。此时 systemd 可能已显示 active，请查看日志确认 ROS 启动。运行中重新插拔声卡后，可在允许中断时重启服务。
- 预检会读取已安装的 `rtc.cfg` 和引用的相机配置。开机时，音频就绪后最多等待 30 秒，确认配置中的相机设备可读写。超时会记录缺失的设备并退出，交由 systemd 按下方规则重试。脚本不会打开相机测试画面。
- 保持项目的输入和输出配置为 `default`。脚本让 Jetson 版 SDL3 通过 ALSA 的 `pulse` 插件访问选中的设备，调用 `bash start_all.sh --no-build --headless`，精简模式追加 `--edge-only`。更新源码后需重新编译。
- 服务使用车端 `ROS_DOMAIN_ID=42` 和 Fast DDS。主进程异常退出后等待 15 秒再试，5 分钟内最多启动 3 次。触发限制并修复故障后，执行 `systemctl --user reset-failed dozer-bringup.service` 再启动。单个 ROS 节点是否正常需查看日志。
- 自启服务和同一工作空间的手动启动互斥。若提示工作空间占用，先停止原进程。冲突退出码为 75，服务不会反复抢占设备。

## 检查和管理

```bash
systemctl --user status dozer-bringup.service
journalctl --user -u dozer-bringup.service -b -n 100 --no-pager
LC_ALL=C pactl info | grep -E '^Default (Sink|Source):'
```

将默认输出和输入与日志中打印的 AB13X 设备名对照。麦克风名称不应以 `.monitor` 结尾。如果一直等待，请检查 `pactl list cards`、`pactl list short sinks` 和 `pactl list short sources`，确认声卡同时有输入和输出，并检查桌面音量、静音状态以及当前用户的设备权限。

```bash
# 立即启动或重启，运行中会中断车端服务
systemctl --user restart dozer-bringup.service

# 仅停止本次运行
systemctl --user stop dozer-bringup.service

# 停止并卸载自启，保留用户组、linger 和当前音频设置
bash jetson_autostart/install.sh --uninstall
```
