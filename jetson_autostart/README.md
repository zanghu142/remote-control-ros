# Jetson 开机自启与 AB13X USB Audio

适用于 JetPack 6、Ubuntu 22.04 和 ROS 2 Humble。用平时运行车端和登录桌面的同一个普通用户，在 Jetson 的项目根目录执行以下命令。不要用 `sudo` 运行整个安装脚本。

## 预检

开机前接好配置中的相机和 AB13X。请使用在 Jetson 上从当前分支编译的程序。完整模式还需要按[项目说明](../README.md#31-一键启动)准备 GPU 环境。预检会读取本次开机的系统日志、检查设备节点并设置默认音频，不打开相机、不加载模型。若板子曾在启动整车程序时卡死，先保持自启关闭并排查故障。

```bash
# 音频依赖已安装时可跳过
sudo apt install pulseaudio-utils libasound2-plugins

# 预检安装文件、启动参数、相机初始化、设备和默认音频，不启动节点
bash jetson_autostart/install.sh --check
```

## 启用自启

预检通过并确认当前版本在板上运行稳定后，再单独执行安装。安装只启用下次开机自启，不会立即启动程序。**从旧版升级也需重新执行安装**，以更新已生成的用户服务。确认输出为 `Restart=no`。

```bash
bash jetson_autostart/install.sh
systemctl --user show dozer-bringup.service -p Restart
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
- 先等待 Jetson 的 `config_gmsl_camera.service` 本次开机正常退出，最多等待 120 秒。该服务负责执行 `/opt/camera_init/camera_init.sh`，自启脚本不会重复执行。手动预检直接检查当前状态。
- 从已安装的 `rtc.cfg` 和引用的相机配置获取所需设备。逐路核对本次初始化的 `videoN init succeed` 日志和设备节点的读写权限。默认需要 `/dev/video0` 到 `/dev/video5`，即使服务返回 0，任一路未确认成功也会跳过自启。请确保运行用户可以读取系统日志。完整模式还检查雷达接口 `can0` 是否存在，不验证雷达数据。
- 相机检查通过后才设置并回读 AB13X 默认输出和麦克风。声卡切换双工模式时会短暂等待输入输出出现。**任一预检失败时，本次跳过自启**，不运行 `start_all.sh`，不触发 systemd 失败重试。服务保留启用状态，下次开机会重新检查。手动 `--check` 失败时返回非零退出码。直接运行 `start_all.sh` 不经过这些设备检查。
- 保持项目的输入和输出配置为 `default`。脚本让 Jetson 版 SDL3 通过 ALSA 的 `pulse` 插件访问选中的设备。
- 完整模式预检通过后直接执行 `./start_all.sh`，默认运行增量编译，不打开预览窗口。首次安装前仍需完成编译，供预检读取已安装的配置。精简模式沿用 `./start_all.sh --no-build --edge-only`，更新源码后需手动编译。
- 服务使用车端 `ROS_DOMAIN_ID=42` 和 Fast DDS。开机自动尝试一次，`Restart=no`，编译失败、程序异常退出或正常结束后均不会自动重启。单个 ROS 节点是否正常需查看日志。
- 自启服务和同一工作空间的手动启动互斥。若提示工作空间占用，先停止原进程。冲突退出码为 75，服务不会反复抢占设备。

## 检查和管理

```bash
systemctl --user status dozer-bringup.service
journalctl --user -u dozer-bringup.service -b -n 100 --no-pager
journalctl --system -b -u config_gmsl_camera.service --no-pager
LC_ALL=C pactl info | grep -E '^Default (Sink|Source):'
```

将默认输出和输入与日志中打印的 AB13X 设备名对照。麦克风名称不应以 `.monitor` 结尾。如果音频检查失败，请检查 `pactl list cards`、`pactl list short sinks` 和 `pactl list short sources`，确认声卡同时有输入和输出，并检查桌面音量、静音状态以及当前用户的设备权限。

```bash
# 排除故障后手动启动，仅在确认允许启动车端时执行
systemctl --user start dozer-bringup.service

# 仅停止本次运行
systemctl --user stop dozer-bringup.service

# 停止并卸载自启，保留用户组、linger 和当前音频设置
bash jetson_autostart/install.sh --uninstall
```
