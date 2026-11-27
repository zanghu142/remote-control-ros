# DozerRtcConsole（UE4.27 + UMG 蓝图版）

`src/remote_drive/dozer_rtc_console` 的 UE4.27 重写版本：
协议、接管状态机、画面合成规则与深色主题保持一致，**界面层全部改成 UMG 控件**，
布局与配色由蓝图（`/Game/UI/WBP_*`）决定，C++ 只负责逻辑和“没有蓝图时的默认布局”。

已在以下环境编译并跑通冒烟测试（VS2019/2022 工具链 + UE 4.27）：

- `DozerRtcConsoleEditor` / `DozerRtcConsole` 两个 Target 均可编译
- `-game -nullrhi -RtcAutoDemo` 自检：4 台模拟设备上线、接管、档位回执、视角切换全部正常

## 界面是怎么搭的（三层）

| 层 | 类 | 职责 |
| --- | --- | --- |
| 挂载 | `ARtcConsolePlayerController` | `CreateWidget(ConsoleWidgetClass)` + `AddToViewport`，把 UMG 界面挂上并给键盘焦点；`ConsoleWidgetClass` 可在蓝图里换 |
| 主界面 | `UConsoleRootWidget` | 页头 + 四页（驾驶监看 / 连接与设备 / 诊断 / 设置）；按钮点击、键盘热键、手柄都在这里；关键容器用 `BindWidgetOptional` 暴露 |
| 子控件 | `UDeviceCardWidget` | 单台设备卡片：设备名/状态/选择/全屏 + `UImage` 视频 + 检测框 |
| | `UDetectionBoxWidget` | 一个检测框（4 条 `UBorder` 描边 + 标签），用 canvas anchors 定位 |
| | `UConsoleSettingsWidget` | 设置页（`UEditableTextBox` / `USpinBox` / `UCheckBox`） |

视频不是自绘：`UImage::SetBrushFromTexture` 显示 `UTexture2D`；
叠框不是自绘：`UCanvasPanel` + `UDetectionBoxWidget` 的 anchors；
进度条用 `UProgressBar`。**没有任何 `SCompoundWidget` / `OnPaint` 自绘代码。**

默认布局由 C++ 在 `RebuildWidget()` 里用 `UWidgetTree` 搭出来（`UBorder`/`UVerticalBox`/`UButton`…），
所以**工程里一个蓝图都没有也能跑**；但只要你提供蓝图，就优先用蓝图的。

### 用代码搭 UMG 布局的两个「默认值陷阱」

这两个都是 4.27 的默认值，踩了会表现为「界面没铺满、几层叠在左上角」：

1. **`UOverlaySlot` 默认是 `HAlign_Left / VAlign_Top`**（不是 Fill）。
   `Overlay->AddChildToOverlay(...)` 后子控件只会按自身期望尺寸贴在左上角，背景层、主列、
   全屏层就会全部叠在一起。统一用 `ConsoleUi::AddOverlayFill()` 把双向对齐改成 Fill。
2. **`HAlign_Fill` 的槽位会把 `USizeBox` 拉满**，`SetWidthOverride()` 只在「期望尺寸」阶段生效，
   被 Fill 拉伸后就失效了。要定宽就得配 `SetHorizontalAlignment(HAlign_Left)`。

另外 `UCanvasPanelSlot` 的默认 `Offsets` 是 `(0,0,100,30)`，直接 `AddChildToCanvas` 不设
`Anchors/Offset` 的控件会是 100×30 —— 视频 `UImage` 的槽位都是每帧按拟合结果显式设置的。

## 快速开始

```text
1. 编译：右键 DozerRtcConsole.uproject -> Generate Visual Studio project files -> Build
   （或 Engine\Build\BatchFiles\Build.bat DozerRtcConsoleEditor Win64 Development -Project=<uproject>）
2. 打开 DozerRtcConsole.uproject
3. 任意空关卡点 Play（Standalone 也行，GameDefaultMap = /Engine/Maps/Entry）
```

`Config/DefaultEngine.ini` 已经把默认 GameMode 指到蓝图：

```ini
GlobalDefaultGameMode=/Game/UI/BP_ConsoleGameMode.BP_ConsoleGameMode_C
```

继承链：`BP_ConsoleGameMode` → `BP_ConsolePlayerController`（ConsoleWidgetClass = `WBP_ConsoleRoot`）
→ `WBP_ConsoleRoot`（CardWidgetClass = `WBP_DeviceCard`，SettingsWidgetClass = `WBP_Settings`）
→ `WBP_DeviceCard`（BoxWidgetClass = `WBP_DetectionBox`）。

### 重新生成蓝图资产

`Content/UI` 下的 6 个蓝图是编辑器脚本生成的，删掉后可以重新生成（不需要开编辑器）：

```bat
"<UE_4.27>\Engine\Binaries\Win64\UE4Editor-Cmd.exe" "<repo>\ue4\DozerRtcConsole\DozerRtcConsole.uproject" ^
  -run=pythonscript -script="<repo>\ue4\DozerRtcConsole\Tools\create_umg_blueprints.py" -unattended -nosplash
```

生成：`WBP_ConsoleRoot` / `WBP_DeviceCard` / `WBP_DetectionBox` / `WBP_Settings` /
`BP_ConsolePlayerController` / `BP_ConsoleGameMode`，并把它们的默认值互相绑好。

## 蓝图怎么改（三种粒度）

**1）只改配色 / 间距 / 字体**（不用碰 C++）

选中 `WBP_DeviceCard` / `WBP_ConsoleRoot`，在 Class Defaults 里改：

- `WBP_DeviceCard`：`CardIdleColor`、`CardSelectedColor`、`VideoBackColor`
- `WBP_DetectionBox`：`EdgeThickness`（框线宽）、`LabelFontSize`
- `WBP_ConsoleRoot`：`CardWidgetClass`、`SettingsWidgetClass`、`bForceBuildDefaultLayout`

**2）替换某块控件（推荐）**

在 `WBP_ConsoleRoot` 的 Designer 里放一个同名控件，C++ 会自动绑定并接管数据刷新：

| 控件名 | 类型 | 作用 |
| --- | --- | --- |
| `ServerStateText` | `UTextBlock` | 右上角服务器状态 |
| `PageSwitcher` | `UWidgetSwitcher` | 四页容器（子控件顺序 = 驾驶监看/连接与设备/诊断/设置） |
| `MonitorGrid` | `UUniformGridPanel` | 2×2 设备卡片 |
| `MonitorRoot` | `UOverlay` | 驾驶监看页根节点 |
| `LogScroll` | `UScrollBox` | 诊断页事件日志 |

`WBP_DeviceCard` 同理：`MainImage`(UImage) / `PipImage`(UImage) / `VideoCanvas`(UCanvasPanel) /
`SlotIndexText` / `DeviceNameText` / `StatusText` / `PlaceholderText` / `SelectButton` / `FullscreenButton`。
名字对上就用你的，对不上就用 C++ 生成的默认控件（`BindWidgetOptional`，不会报错）。

**3）完全自绘**

放一个空的根面板 + 自己的控件（记得给上面那些名字），C++ 检测到根面板已有内容且缺少关键控件时
会打印告警并跳过默认布局；也可以先勾 `bForceBuildDefaultLayout` 拿到默认布局再逐个替换。

**4）按钮接到自己的蓝图逻辑**

`URtcConsoleSubsystem` 的相关方法都是 `BlueprintCallable`：
`RequestOpenRoom / RequestCloseRoom / QueryRooms / JoinRoom / LeaveRoom / SelectSlot /
ToggleViewMode / BeginTakeover / EndTakeover / EmergencyStop / RequestGearForward|Neutral|Reverse /
AdjustThrottle`，`IsTakeoverActive / GetThrottle / GetServerStateText` 是 `BlueprintPure`。
蓝图里 `Get Game Instance -> Get Subsystem (RtcConsoleSubsystem)` 就能直接调。

C++ 里已有按钮的回调都是 `UFUNCTION`，想换样式直接改 `WBP_*` 里对应控件的 Style 即可。

## 默认行为：内置模拟端

`bUseMockTransport=True`（默认）时用 `FMockRtcTransport` 模拟 4 台 edge：500ms 登录、点“创建房间”后
4 台设备依次上线（`car_1`…`car_4`，session 1001…1004），开 `vehicle.control.v1` /
`vehicle.event.v1` / `vehicle.state.v1` / `perception.fused.v1` 通道，以 6fps 生成
`stereo`（左右拼接）/`surround_grid`/4 路环视画面，20Hz 回 `vehicle.state.v1`，5Hz 回融合叠框；
它**真实解析**下发的 protobuf，用 `FDriveCommandGate` 复刻序号单调与 300ms 看门狗。

所以点「接管」→ 按方向键 → 状态栏的档位/看门狗/指令序号会随指令变化，
按 D/N/R 能在「诊断 → 事件日志」看到 edge 的 EventAck 回执。

## 按键

| 动作 | 键 | 说明 |
| --- | --- | --- |
| `select_1..4` | `1` `2` `3` `4` | 选择设备槽位 |
| `takeover` / `release_takeover` | `C` / `Q` | 接管 / 停止并退出 |
| `brake_takeover` | `B` | 按住制动；未接管时按下即制动接管 |
| `stop_and_release` | `X` | 急停并退出接管 |
| `gear_forward/neutral/reverse` | `D` `N` `R` | 档位请求（`vehicle.event.v1`） |
| `throttle_up/down` | `=` `-` | 油门 ±0.05 |
| `forward/reverse/left/right` | ↑ ↓ ← → | 连续驾驶输入 |
| `emergency_stop` | `Space` | 急停 |
| `toggle_view` | `S` | 双目 / 环视（`video.view_control.v1`） |
| `toggle_interleave` | `I` | 双目像素交错显示（左右眼按列交替重排） |
| `escape` | `Esc` | 退出全屏监看 |

手柄：右摇杆转向、十字键上下前进/后退、左右键机器狗横移（100ms 心跳）、扳机油门 ±、肩键制动。

## 无人值守自检

```bat
"<UE_4.27>\Engine\Binaries\Win64\UE4Editor.exe" "<repo>\ue4\DozerRtcConsole\DozerRtcConsole.uproject" ^
  -game -nullrhi -RtcAutoDemo -seconds=10
```

加 `-RtcShot` 则会**先切到每一页各截一张图、最后进一次全屏监看再截一张**（需要真实渲染，不能加
`-nullrhi`），产物在 `Saved/Screenshots/`：`ConsolePage0..3.png` + `ConsoleFullscreen.png`。
用来核对版式改动，不用人盯着窗口：

```bat
"<UE_4.27>\Engine\Binaries\Win64\UE4Editor.exe" "<repo>\ue4\DozerRtcConsole\DozerRtcConsole.uproject" ^
  -game -windowed -resx=1600 -resy=900 -RtcAutoDemo -RtcShot -seconds=11
```

日志里还会打一行实际布局尺寸，便于确认「是不是真的铺满了」：

```text
布局尺寸：根=1921x1080 主列=1921x1080 页容器=1921x1020 卡片0=934x425
```

实测输出（`Saved/Logs/DozerRtcConsole.log`）：

```text
UMG 控制台界面已构建：页数=4 卡片=4
设备标识：car_1 session=1001（×4 台）
drive seq=1 dir=stop steer=center        ← 接管先发一帧停车
已进入接管状态，设备：1001
已请求档位：前进 / 回执 gear:前进：接受
切换视角：surround
[自检] 接管=1 链路就绪=1 反馈=1 档位=1 看门狗停止=0 视频帧=2298
```

## 目录与对应关系

```
ue4/DozerRtcConsole/
├─ Config/                         DefaultEngine.ini（默认 GameMode 指向蓝图）/ DefaultGame.ini / DefaultInput.ini
├─ Content/UI/                     6 个 UMG/蓝图资产（脚本生成，可直接在编辑器里改）
├─ Tools/create_umg_blueprints.py  生成上面这些资产并互相绑定
└─ Source/DozerRtcConsole/
   ├─ Public|Private/Core/         纯 C++，与 UE 无关，逐字节对齐 edge
   │   ├─ ConsoleTypes.h           协议常量/枚举/结构
   │   ├─ VehicleProtocol.*        protobuf 手写编解码 + FDriveCommandGate
   │   ├─ ViewProtocol.*           20 字节视角控制帧
   │   ├─ FusedDetection.*         proto3 解析/编码 + 相机分路 500ms 过期
   │   ├─ VehicleInput.*           油门/方向盘换算、手柄机器狗边沿、控制目标注册表
   │   ├─ DeviceSlots.h            设备名 -> 4 个槽位（含冲突判定）
   │   └─ CompositeLayout.*        画面合成 + 检测框映射
   ├─ Public|Private/Rtc/          IRtcTransport 抽象 + FMockRtcTransport（4 台虚拟 edge）
   │   ├─ VtsRtcTransport.*        真实 vtsrtc：运行期加载 vtsrtc.dll，绑定 c_rtc.h 的 C ABI
   │   └─ VtsRtcAbi.h              vtsrtc C ABI 的最小内联声明（函数指针在运行时解析）
   ├─ Public|Private/Console/      RtcConsoleSubsystem（= 原 RtcConsoleApp）+ RtcConsoleSettings
   └─ Public|Private/UI/
       ├─ ConsoleUiStyle.h         配色 + 中文字体 + 控件工厂（UBorder/UTextBlock/UButton）
       ├─ ConsoleRootWidget.*      主界面（= DrawUi / DrawVideoPanel / DrawControlPanel / 诊断页）
       ├─ DeviceCardWidget.*       设备卡片（= DrawVideoCard + DrawVisionDetectionOverlay）
       ├─ DetectionBoxWidget.*     叠框（= ImGui 的框 + 标签）
       ├─ ConsoleSettingsWidget.*  设置页（= 原 JSON 设置面板）
       ├─ RtcConsolePlayerController.*  CreateWidget + 输入模式 + 焦点
       └─ RtcConsoleGameMode.*     只指定 PlayerController
```

| 原实现 | 本工程 |
| --- | --- |
| `RtcConsoleApp::Init/Run`（SDL3 窗口 + ImGui 主循环） | `ARtcConsolePlayerController::BeginPlay` + `UUserWidget::NativeTick` |
| `DrawUi` 四页 + 页头 + 服务徽标 | `UConsoleRootWidget`（页签按钮切 `UWidgetSwitcher`） |
| `DrawVideoPanel` + `ComputeVideoCompositeLayout` | `UDeviceCardWidget::LayoutVideo` + `ComputeVideoCompositeLayout` |
| `DrawVisionDetectionOverlay` / `MapDetectionRectToImage` | `UDeviceCardWidget::RefreshDetections` + `MapDetectionRectToImage` |
| `UpdateTextureFromFrame`（glTexImage2D） | `URtcConsoleSubsystem::UpdateStreamTexture` + `UImage::SetBrushFromTexture` |
| `VehicleControlTargetRegistry` / `GamepadDogActionState` | 同名类，`Core/VehicleInput.*` |
| `EncodeDriveCommand` / `DecodeEnvelope`（nanopb） | `Core/VehicleProtocol.*` 手写 wire format |
| `FusedDetectionView` | `FFusedDetectionView` |
| `rtc.cfg` / `console.cfg`（JSON） | `URtcConsoleSettings`（`Config/DefaultGame.ini`）+ 设置页 |

## 协议要点（与 edge 一致）

- `vehicle.control.v1` / `vehicle.event.v1` / `vehicle.state.v1`：protobuf，envelope
  字段 1=magic(`0x314c4356`)、2=major、3=minor、4=type、5=seq，payload oneof
  10=drive_command / 11=set_gear / 12=event_ack / 13=vehicle_state / 14=dog_action；
  操作台以 **50Hz（20ms）** 发送驾驶帧，每帧 seq 递增。
- `video.view_control.v1`：20 字节定长小端
  `magic(u32) major(u16) minor(u16) seq(u64) enable_view(u32)`。
- `device.identity.v1`：ASCII 设备名（≤64 字节）。
- `perception.fused.v1`：`dozer.perception.v1.FusedSnapshot`；`source_id = "camera:<name>"`
  按相机分路缓存，500ms 过期，序号不新则丢弃。

没有引入 protobuf 运行时：编解码按字段号手写 varint / fixed32 / length-delimited，
与 nanopb 产物字节一致，解码时跳过未知字段。

## 接入真实 vtsrtc

本工程已经把 vtsrtc 的 C ABI（`Source/DozerRtcConsole/ThirdParty/VTSRTC/include/vtsrtc/c_rtc.h`）接上，实现为
`Rtc/VtsRtcTransport.*`，**运行期动态加载** `vtsrtc.dll`，不静态链接。Windows 版 DLL 由
`Source/DozerRtcConsole/ThirdParty/VTSRTC/lib/vtsrtc.dll` 提供，构建时由 Build.cs 拷到 `Binaries/Win64`。

1. `MakeVtsRtcTransport()` 按顺序查找动态库：设置里的 `VtsRtcLibraryPath` → 环境变量
   `DOZER_VTSRTC_DLL` → `vtsrtc.dll`/`libvtsrtc.dll` → exe 目录 → 工程目录 → `Binaries/Win64`
   → `Source/DozerRtcConsole/ThirdParty/VTSRTC/lib/vtsrtc.dll`。
2. 找到后从 DLL 里解析 `RtcInitAgentV2 / RtcDestoryAgent / RtcOpenRoom / RtcCloseRoom /
   RtcJoinRoom / RtcLeaveRoom / RtcQueryRooms / RtcDestoryRooms / RtcSendData / RtcAddDataChannel`
   等符号；`Start()` 里注册回调（房间/P2P/DataChannel/服务器状态、收消息/音频/视频）并声明
   6 条数据通道（vehicle.control/vehicle.event/vehicle.state/video.view_control/
   device.identity/perception.fused）。
3. vtsrtc 回调在它自己的线程触发，直接 `EmitXxx`，`URtcConsoleSubsystem` 经事件队列搬到游戏线程，
   状态机、叠框、UMG 界面都不需要改。
4. **启用方式**：把 `vtsrtc.dll` 放到 exe 目录（或填 `VtsRtcLibraryPath`），在
   Project Settings → Game → RTC Console 里取消勾选 `bUseMockTransport`。找不到库或缺符号时
   会自动回退到模拟端并在日志里提示，不会崩溃。
5. **配置文件**：固定从 `Content/Common/rtc.cfg` 读取（不再自动生成、也不再读设置里的路径）。
   文件不存在时会报错并**不启动** vtsrtc（日志与界面事件都会提示，不会回退模拟端）。

`VtsRtcTransport::OnFrameCb` 会自动适配像素格式：本机 Windows `vtsrtc.dll` 实际回调是
**4 字节/像素、字节序 A,R,G,B（alpha 在首字节）**，直接当 BGRA 上传会把 255 的 alpha 当蓝色、
整屏偏蓝；代码会自动判别 alpha 位置并转成 BGRA。若某个构建直接给 I420(YUV420p)，也会自动转 BGRA。
转换后 `FRtcVideoFrame` 统一是 `Dimension=4` 的 BGRA8，供 UI 与叠框使用。
（调试：`-RtcDumpFrame` 会把转换后的第一帧存到 `Saved/rtc_frame_dump.bgra`。）

### Windows 真实链路联调（已实测）

- **ABI 版本**：本工程按**新版 c_rtc.h**（`RecvFrameHandler/RecvAudioFrameHandler/ChannelNetworkStatsHandler`
  第一个参数都是 `RtcSessionId`）绑定。注意 `G:\Code\DriverSim` 里那份 19MB 的旧 `vtsrtc.dll` 是**旧 ABI**
  （收帧/收音频回调没有 sessionId），与本工程不兼容，不要拿来替换。
- **实测**：`bUseMockTransport=False` + `ApiServer/SignalingServer=120.55.189.142:9090`，
  日志依次出现 `vtsrtc RtcInitAgentV2 -> 0(OK)` → `服务器状态：已登录` → `P2P connected` →
  6 条 DataChannel `state=1` → `设备标识：car_1 session=xxx`；对端发布 `stereo` 时
  `[自检] ... 视频帧=N`（真实解码帧）且 `接管=1 链路就绪=1`，对端同时收到 50Hz 的
  `vehicle.control.v1` 驾驶帧。
- **没有真实边缘端时**可用 `Tools/rtc_test_broadcaster.py`（用同一份 `vtsrtc.dll`）充当广播端：
  它会开一个房间并持续发送 `stereo` I420 测试画面与 `car_1` 设备标识，便于验证接收/叠框/交错全链路。
  用法：`python Tools/rtc_test_broadcaster.py`（先跑它，再把控制台 `RoomId` 设为同一个房间）。


## 与原始实现的差异

| 项目 | 说明 |
| --- | --- |
| 像素交错显示（`toggle_interleave`） | 已移植：`URtcConsoleSubsystem::UpdateStreamTexture` 在 CPU 端把双目 SBS 帧按列交替重排成单眼满幅纹理，键 `I` 切换；叠框在交错模式下按整幅映射。 |
| 音频 | 已接远端回放：`IRtcTransport::OnAudioFrame` → `USoundWaveProcedural`（`URtcConsoleSubsystem::HandleAudioFrame`），模拟端 48kHz/双声道/20ms 生成音频；本机麦克风上行未接（需平台采集后端）。 |
| 多显示器全屏 | 改为单窗口全屏监看 + 卡片「全屏」按钮。 |
| 房间下拉框 | 用 `<` 按钮在房间列表里循环选择（UMG ComboBox 需要固定选项，不适合动态房间）。 |
| 设置存储 | JSON → `UDeveloperSettings`（`Config/DefaultGame.ini`），字段一一对应。 |
| 中文字体 | 在常见路径找 `msyh.ttc` / `simhei.ttf` / NotoSansCJK / 文泉驿，用 `FCompositeFont` 加载；找不到时退回默认字体（中文会是方块）。 |

## 已知限制

- 模拟端画面较小（stereo 480×270、单路 320×180），只为验证链路；接真机按真实分辨率走。
- 手柄轴依赖 `PlayerInput` 的轴状态；无响应时在 `DefaultInput.ini` 补 `AxisMappings`。
- 直接双击 `Binaries/Win64/DozerRtcConsole.exe` 会按“已安装”模式找 pak 而缺引擎资源，
  开发期用 `UE4Editor.exe <uproject> -game` 启动；打包走 `RunUAT BuildCookRun`。
- 模拟端在 `-nullrhi` 下不受 vsync 限制，帧数会明显多于 6fps；真机由 SDK 决定。
