// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console/src/app/main.cpp (RtcConsoleApp)
#include "Console/RtcConsoleSubsystem.h"

#include "Console/RtcConsoleSettings.h"
#include "DozerRtcConsole.h"
#include "Core/CompositeLayout.h"
#include "Core/DeviceSlots.h"
#include "Core/VehicleProtocol.h"
#include "Core/ViewProtocol.h"
#include "Engine/Texture2D.h"
#include "Engine/GameInstance.h"
#include "Components/AudioComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundWaveProcedural.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/DateTime.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Rtc/MockRtcTransport.h"
#include "Rtc/VtsRtcTransport.h"
#include "TextureResource.h"

#include <algorithm>
#include <array>
#include <string>

using namespace dozer::console;

namespace
{
constexpr double kVehicleDriveIntervalMs = 20.0;
constexpr int32 kMaxLogLines = 300;
constexpr int32 kMaxFusedBytes = 16 * 1024;

FString Label(const char* Ansi)
{
	return FString(ANSI_TO_TCHAR(Ansi));
}

FString ServerStateText(ERtcServerState State)
{
	switch (State)
	{
	case ERtcServerState::Disconnected: return TEXT("未连接");
	case ERtcServerState::Connecting: return TEXT("连接中");
	case ERtcServerState::Logined: return TEXT("已登录");
	case ERtcServerState::Reconnecting: return TEXT("重连中");
	case ERtcServerState::Failed: return TEXT("连接失败");
	default: return TEXT("未知");
	}
}

FString GearText(EGear Gear)
{
	switch (Gear)
	{
	case EGear::Neutral: return TEXT("空档");
	case EGear::Forward: return TEXT("前进");
	case EGear::Reverse: return TEXT("倒档");
	default: return TEXT("未知");
	}
}

FString P2PStateText(ERtcP2PState State)
{
	switch (State)
	{
	case ERtcP2PState::Connecting: return TEXT("connecting");
	case ERtcP2PState::Connected: return TEXT("connected");
	case ERtcP2PState::Disconnected: return TEXT("disconnected");
	case ERtcP2PState::Closed: return TEXT("closed");
	case ERtcP2PState::Failed: return TEXT("failed");
	default: return TEXT("unknown");
	}
}

std::size_t ScaleIndexNearest(std::size_t Dst, std::size_t DstCount, std::size_t SrcCount)
{
	if (DstCount <= 1 || SrcCount <= 1)
	{
		return 0;
	}
	const uint64_t Numerator = static_cast<uint64_t>(Dst) * static_cast<uint64_t>(SrcCount - 1);
	const uint64_t Denominator = static_cast<uint64_t>(DstCount - 1);
	return static_cast<std::size_t>((Numerator + Denominator / 2) / Denominator);
}

// 把左右拼接（SBS）的 BGRA 帧重排成逐列交替的单眼画面，对应原实现
// RasterizeFrameToRenderedHorizontalInterleave（toggle_interleave）。
void RasterizeHorizontalInterleave(const uint8_t* Src, int32_t Width, int32_t Height, TArray<uint8>& Out)
{
	if (Src == nullptr || Width < 2 || (Width % 2) != 0 || Height <= 0)
	{
		return;
	}
	const std::size_t W = static_cast<std::size_t>(Width);
	const std::size_t H = static_cast<std::size_t>(Height);
	const std::size_t Half = W / 2;
	const std::size_t SrcRowBytes = W * 4;
	const std::size_t DstRowBytes = W * 4;
	const std::size_t LeftColumns = (W + 1) / 2;
	const std::size_t RightColumns = W / 2;
	Out.SetNumUninitialized(static_cast<int32>(W * H * 4));
	uint8_t* Dst = Out.GetData();
	for (std::size_t Y = 0; Y < H; ++Y)
	{
		const std::size_t SrcY = ScaleIndexNearest(Y, H, H);
		const uint8_t* LeftRow = Src + SrcY * SrcRowBytes;
		const uint8_t* RightRow = LeftRow + Half * 4;
		uint8_t* DstRow = Dst + Y * DstRowBytes;
		for (std::size_t X = 0; X < W; ++X)
		{
			const bool bUseLeft = (X % 2) == 0;
			const std::size_t HalfIndex = X / 2;
			const std::size_t SrcX = ScaleIndexNearest(HalfIndex, bUseLeft ? LeftColumns : RightColumns, Half);
			const uint8_t* SrcPixel = (bUseLeft ? LeftRow : RightRow) + SrcX * 4;
			DstRow[X * 4 + 0] = SrcPixel[0];
			DstRow[X * 4 + 1] = SrcPixel[1];
			DstRow[X * 4 + 2] = SrcPixel[2];
			DstRow[X * 4 + 3] = SrcPixel[3];
		}
	}
}
} // anonymous namespace

void URtcConsoleSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	StartSeconds = FPlatformTime::Seconds();
	LastTickMs = 0;
	bAutoDemo = FParse::Param(FCommandLine::Get(), TEXT("RtcAutoDemo"));

	InitializeStateFromSettings();
	StartTransport();

	AppendLog(FString::Printf(TEXT("目标房间：%s"), *GetSettings()->RoomId));
	AppendLog(FString::Printf(TEXT("自动创建房间：%s"), GetSettings()->bAutoOpenRoom ? TEXT("开启") : TEXT("关闭")));
	AppendLog(bUsingMockTransport
		? TEXT("传输层：内置模拟端（4 台虚拟设备）")
		: TEXT("传输层：vtsrtc（真实 RTC）"));

	bInitialized = true;
}

void URtcConsoleSubsystem::Deinitialize()
{
	bInitialized = false;
	StopTransport();

	for (auto& Pair : StreamTextures)
	{
		if (Pair.Value)
		{
			Pair.Value->RemoveFromRoot();
		}
	}
	StreamTextures.Empty();
	Streams.Empty();

	Super::Deinitialize();
}

TStatId URtcConsoleSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(URtcConsoleSubsystem, STATGROUP_Tickables);
}

URtcConsoleSettings* URtcConsoleSubsystem::GetSettings() const
{
	return GetMutableDefault<URtcConsoleSettings>();
}

void URtcConsoleSubsystem::InitializeStateFromSettings()
{
	URtcConsoleSettings* Settings = GetSettings();
	Settings->NormalizeSlots();

	std::array<std::string, 4> Bindings;
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Bindings[Index] = TCHAR_TO_UTF8(*Settings->DeviceSlots[Index]);
	}
	DeviceSlots.Configure(Bindings);
}

void URtcConsoleSubsystem::StartTransport()
{
	StopTransport();

	URtcConsoleSettings* Settings = GetSettings();
	FRtcConfig Config;
	Config.ApiServer = TCHAR_TO_UTF8(*Settings->ApiServer);
	Config.SignalingServer = TCHAR_TO_UTF8(*Settings->SignalingServer);
	Config.bLan = Settings->bLan;
	Config.bUseMock = Settings->bUseMockTransport;
	Config.ConfigPath = TCHAR_TO_UTF8(*Settings->VtsRtcConfigPath);
	Config.LibraryPath = TCHAR_TO_UTF8(*Settings->VtsRtcLibraryPath);
	for (const FString& DeviceId : Settings->DeviceSlots)
	{
		Config.MockDeviceIds.push_back(TCHAR_TO_UTF8(*DeviceId));
	}

	bUsingMockTransport = Settings->bUseMockTransport;
	if (!bUsingMockTransport)
	{
		// 真实 vtsrtc 固定从 Content/Common/rtc.cfg 读取；找不到直接报错，不启动（也不回退模拟端）。
		const FString RtcCfgPath = FPaths::ConvertRelativePathToFull(
			FPaths::ProjectContentDir() / TEXT("Common/rtc.cfg"));
		if (!FPaths::FileExists(RtcCfgPath))
		{
			AppendLog(FString::Printf(TEXT("错误：未找到 rtc.cfg（%s），vtsrtc 未启动"), *RtcCfgPath));
			UE_LOG(LogRtcConsole, Error, TEXT("未找到 rtc.cfg：%s（vtsrtc 未启动）"), *RtcCfgPath);
			return;
		}
		// 运行期加载 vtsrtc.dll 并绑定 c_rtc.h 的 C ABI；找不到库或缺符号时回退模拟端。
		Transport = MakeVtsRtcTransport(Config);
		if (!Transport)
		{
			AppendLog(TEXT("未找到可用的 vtsrtc 运行库，回退到模拟端"));
			bUsingMockTransport = true;
		}
	}
	if (!Transport)
	{
		Transport = MakeMockRtcTransport();
	}

	BindTransportCallbacks();
	Transport->Start(Config);
	Transport->SetVideoSource(TCHAR_TO_UTF8(*Settings->VideoSource));
}

void URtcConsoleSubsystem::StopTransport()
{
	if (Transport)
	{
		Transport->Shutdown();
		Transport.reset();
	}
	Streams.Empty();
	Feedbacks.Empty();
	Detections.Empty();
	NetStats.Empty();
	NetStatsSnapshot.Empty();
	Rooms.Empty();
	ControlTargets.Clear();
	ServerState = ERtcServerState::Disconnected;
	StopAudio();
}

void URtcConsoleSubsystem::BindTransportCallbacks()
{
	if (!Transport)
	{
		return;
	}

	Transport->OnServerState = [this](ERtcServerState State)
	{
		EnqueueEvent([this, State]() { HandleServerState(State); });
	};
	Transport->OnRoomEvent = [this](const std::string& Operation, const std::string& RoomId)
	{
		const FString OperationText = FString(UTF8_TO_TCHAR(Operation.c_str()));
		const FString RoomText = FString(UTF8_TO_TCHAR(RoomId.c_str()));
		EnqueueEvent([this, OperationText, RoomText]()
		{
			AppendLog(FString::Printf(TEXT("房间事件：%s %s"), *OperationText, *RoomText));
		});
	};
	Transport->OnP2PState = [this](uint32_t SessionId, ERtcP2PState State)
	{
		EnqueueEvent([this, SessionId, State]() { HandleP2PState(SessionId, State); });
	};
	Transport->OnChannelState = [this](uint32_t SessionId, const std::string& ChannelLabel, ERtcChannelState State)
	{
		const FString Channel = FString(UTF8_TO_TCHAR(ChannelLabel.c_str()));
		EnqueueEvent([this, SessionId, Channel, State]() { HandleChannelState(SessionId, Channel, State); });
	};
	Transport->OnMessage = [this](uint32_t SessionId, const std::string& ChannelLabel,
		const uint8_t* Data, std::size_t Size)
	{
		const FString Channel = FString(UTF8_TO_TCHAR(ChannelLabel.c_str()));
		TArray<uint8> Payload;
		if (Data && Size > 0)
		{
			Payload.Append(Data, static_cast<int32>(Size));
		}
		EnqueueEvent([this, SessionId, Channel, Payload]() { HandleMessage(SessionId, Channel, Payload); });
	};
	Transport->OnFrame = [this](const FRtcVideoFrame& Frame)
	{
		FRtcVideoFrame Copy = Frame;
		EnqueueEvent([this, Copy]() { HandleFrame(Copy); });
	};
	Transport->OnNetStats = [this](const FRtcNetStats& Stats)
	{
		FRtcNetStats Copy = Stats;
		EnqueueEvent([this, Copy]() { HandleNetStats(Copy); });
	};
	Transport->OnAudioFrame = [this](const FRtcAudioFrame& Frame)
	{
		FRtcAudioFrame Copy = Frame;
		EnqueueEvent([this, Copy]() { HandleAudioFrame(Copy); });
	};
	Transport->OnRoomList = [this](const std::vector<std::string>& InRooms)
	{
		TArray<FString> Copy;
		for (const std::string& Room : InRooms)
		{
			Copy.Add(FString(UTF8_TO_TCHAR(Room.c_str())));
		}
		EnqueueEvent([this, Copy]()
		{
			Rooms = Copy;
			SelectedRoomIndex = FMath::Clamp(SelectedRoomIndex, 0, FMath::Max(0, Rooms.Num() - 1));
			AppendLog(FString::Printf(TEXT("房间列表：%d 个"), Rooms.Num()));
		});
	};
}

void URtcConsoleSubsystem::EnqueueEvent(TFunction<void()>&& Event)
{
	FScopeLock Lock(&EventsMutex);
	// 限流，避免极端情况下无限堆积
	if (PendingEvents.Num() > 4096)
	{
		PendingEvents.RemoveAt(0, 1024);
	}
	PendingEvents.Add(MoveTemp(Event));
}

void URtcConsoleSubsystem::DrainEvents()
{
	TArray<TFunction<void()>> Local;
	{
		FScopeLock Lock(&EventsMutex);
		Local = MoveTemp(PendingEvents);
		PendingEvents.Reset();
	}
	for (TFunction<void()>& Event : Local)
	{
		Event();
	}
}

void URtcConsoleSubsystem::Tick(float DeltaTime)
{
	if (!bInitialized || !Transport)
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();
	Transport->Tick(DeltaTime);
	DrainEvents();

	MergeInputs();
	if (bTakeoverActive)
	{
		SteeringAngleDeg = UpdateSteeringAngle(SteeringAngleDeg, MergedInput.bLeft,
			MergedInput.bRight, DeltaTime, GetSettings()->SteeringWheelRangeDeg);
	}

	TickControl(Now);
	TickAutoDemo(Now);
}

void URtcConsoleSubsystem::TickAutoDemo(double NowSeconds)
{
	if (!bAutoDemo)
	{
		return;
	}
	if (AutoDemoStep == 0 && ServerState == ERtcServerState::Logined && NowSeconds - StartSeconds >= 0.8)
	{
		AutoDemoStep = 1;
		if (bUsingMockTransport)
		{
			RequestOpenRoom();
		}
		else
		{
			// 真实链路：直接加入配置里的房间（不依赖下拉列表的索引）。
			RequestQueryRooms();
			if (Transport != nullptr)
			{
				const FString Room = GetSettings()->RoomId;
				Transport->JoinRoom(TCHAR_TO_UTF8(*Room));
				AppendLog(FString::Printf(TEXT("请求加入房间 %s"), *Room));
			}
		}
	}
	if (AutoDemoStep == 1 && NowSeconds - StartSeconds >= 4.0)
	{
		AutoDemoStep = 2;
		SelectSlot(0);
		AppendLog(FString::Printf(TEXT("[自检] 选中画面 0，当前设备：%d"), ViewedSession));
	}
	if (AutoDemoStep == 2 && NowSeconds - StartSeconds >= 5.0)
	{
		AutoDemoStep = 3;
		BeginTakeover();
	}
	if (AutoDemoStep == 3 && NowSeconds - StartSeconds >= 6.0)
	{
		AutoDemoStep = 4;
		AdjustThrottle(0.25f);
		RequestGear(EGear::Forward);
		ToggleViewMode();
		TogglePixelInterleave();
	}
	if (AutoDemoStep == 4 && NowSeconds - StartSeconds >= 8.0)
	{
		AutoDemoStep = 5;
		const FConsoleFeedbackView Feedback = GetFeedback(GetControlTargetSession());
		AppendLog(FString::Printf(
			TEXT("[自检] 接管=%d 链路就绪=%d 反馈=%d 档位=%d 看门狗停止=%d 视频帧=%llu 音频帧=%llu 交错=%d"),
			bTakeoverActive ? 1 : 0, IsControlTargetReady() ? 1 : 0, Feedback.bValid ? 1 : 0,
			static_cast<int32>(Feedback.Gear), Feedback.bWatchdogStopped ? 1 : 0,
			static_cast<unsigned long long>(ReceivedVideoFrames),
			static_cast<unsigned long long>(ReceivedAudioFrames),
			bPixelInterleave ? 1 : 0));
	}
}

void URtcConsoleSubsystem::TickControl(double NowSeconds)
{
	if (!bControlEnabled && !bTakeoverActive)
	{
		return;
	}
	if (!ControlTargets.IsSelectedTargetReady())
	{
		if (bTakeoverActive)
		{
			ClearVehicleInput();
			bControlEnabled = false;
			AppendLog(TEXT("控制链路中断，已退出接管"));
		}
		return;
	}
	if ((NowSeconds - LastDriveSentSeconds) * 1000.0 < kVehicleDriveIntervalMs)
	{
		return;
	}
	LastDriveSentSeconds = NowSeconds;
	SendDriveCommand(false);
}

// ---------------------------------------------------------------------------
// 房间会话
// ---------------------------------------------------------------------------
void URtcConsoleSubsystem::RequestOpenRoom()
{
	if (!Transport)
	{
		return;
	}
	Transport->OpenRoom(TCHAR_TO_UTF8(*GetSettings()->RoomId));
	AppendLog(FString::Printf(TEXT("请求创建房间 %s"), *GetSettings()->RoomId));
}

void URtcConsoleSubsystem::RequestCloseRoom()
{
	if (!Transport)
	{
		return;
	}
	Transport->CloseRoom(TCHAR_TO_UTF8(*GetSettings()->RoomId));
	ResetSessionState(true);
}

void URtcConsoleSubsystem::RequestQueryRooms()
{
	if (Transport)
	{
		Transport->QueryRooms();
	}
}

void URtcConsoleSubsystem::RequestJoinRoom()
{
	if (!Transport)
	{
		return;
	}
	const FString Room = Rooms.IsValidIndex(SelectedRoomIndex) ? Rooms[SelectedRoomIndex] : GetSettings()->RoomId;
	Transport->JoinRoom(TCHAR_TO_UTF8(*Room));
	AppendLog(FString::Printf(TEXT("请求加入房间 %s"), *Room));
}

void URtcConsoleSubsystem::RequestLeaveRoom()
{
	if (!Transport)
	{
		return;
	}
	Transport->LeaveRoom();
	ResetSessionState(true);
}

void URtcConsoleSubsystem::SetSelectedRoomIndex(int32 Index)
{
	SelectedRoomIndex = FMath::Clamp(Index, 0, FMath::Max(0, Rooms.Num() - 1));
}

FString URtcConsoleSubsystem::GetServerStateText() const
{
	return ServerStateText(ServerState);
}

// ---------------------------------------------------------------------------
// 设备与画面
// ---------------------------------------------------------------------------
TArray<FConsoleSlotView> URtcConsoleSubsystem::BuildSlotViews() const
{
	TArray<FConsoleSlotView> Views;
	const std::array<FDeviceSlot, 4> Slots = DeviceSlots.Snapshot();
	for (int32 Index = 0; Index < 4; ++Index)
	{
		FConsoleSlotView View;
		View.DeviceId = FString(UTF8_TO_TCHAR(Slots[Index].DeviceId.c_str()));
		View.SessionId = static_cast<int32>(Slots[Index].SessionId);
		View.bConflict = Slots[Index].bConflict;
		View.bOnline = View.SessionId != 0;
		for (const auto& Pair : Streams)
		{
			if (Pair.Value.SessionId == View.SessionId && View.bOnline)
			{
				View.bHasVideo = true;
				break;
			}
		}
		View.StatusText = View.bConflict ? TEXT("标识冲突")
			: View.bHasVideo ? TEXT("视频在线")
			: View.bOnline ? TEXT("设备在线")
			: TEXT("设备离线");
		Views.Add(View);
	}
	return Views;
}

void URtcConsoleSubsystem::SelectSlot(int32 SlotIndex)
{
	const TArray<FConsoleSlotView> Slots = BuildSlotViews();
	if (!Slots.IsValidIndex(SlotIndex))
	{
		return;
	}
	if (Slots[SlotIndex].SessionId == 0)
	{
		AppendLog(TEXT("无法接管：该画面位置没有设备"));
		return;
	}
	const int32 Target = Slots[SlotIndex].SessionId;
	const int32 NextView = ViewedSession == Target ? 0 : Target;
	if (!bTakeoverActive)
	{
		ViewedSession = NextView;
		return;
	}

	// 接管中切换设备：先让旧设备停车，失败则保持原设备
	DogActions.StopForDisconnect([this](EDogActionType Action, float Speed, bool bLogSuccess)
	{
		return SendDogAction(Action, Speed, bLogSuccess);
	});
	EmergencyStop();
	const bool bPreviousReady = ControlTargets.IsSelectedTargetReady();
	const bool bPreviousStopped = SendDriveCommand(true);
	ClearVehicleInput();
	bControlEnabled = false;
	if (bPreviousReady && !bPreviousStopped)
	{
		AppendLog(TEXT("接管已取消：前一设备停止指令发送失败"));
		return;
	}
	ViewedSession = NextView;
}

void URtcConsoleSubsystem::SelectSlotForFullscreen(int32 SlotIndex)
{
	const TArray<FConsoleSlotView> Slots = BuildSlotViews();
	if (!Slots.IsValidIndex(SlotIndex) || Slots[SlotIndex].SessionId == 0)
	{
		return;
	}
	if (ViewedSession == Slots[SlotIndex].SessionId)
	{
		return; // 已经是该路，避免 SelectSlot 再次点击把选择取消掉
	}
	SelectSlot(SlotIndex);
	AppendLog(FString::Printf(TEXT("全屏选中第 %d 路画面（session=%d）"), SlotIndex + 1, Slots[SlotIndex].SessionId));
}

void URtcConsoleSubsystem::ToggleViewMode()
{
	// 未选择设备时自动选第一个在线画面，让 S 键无需先点卡片也能切换双目/环视。
	if (ViewedSession == 0)
	{
		const TArray<FConsoleSlotView> Slots = BuildSlotViews();
		for (const FConsoleSlotView& Slot : Slots)
		{
			if (Slot.SessionId != 0)
			{
				ViewedSession = Slot.SessionId;
				AppendLog(FString::Printf(TEXT("未选择设备，视角切换自动选中 session=%d"), ViewedSession));
				break;
			}
		}
	}
	if (ViewedSession == 0)
	{
		AppendLog(TEXT("无法切换视角：当前没有可用的在线画面"));
		return;
	}
	const EViewMode Mode = GetViewMode(ViewedSession);
	RequestViewMode(static_cast<uint32>(ViewedSession),
		Mode == EViewMode::Binocular ? EViewMode::Surround : EViewMode::Binocular);
}

void URtcConsoleSubsystem::RequestViewMode(uint32 SessionId, EViewMode Mode)
{
	if (!Transport || SessionId == 0)
	{
		return;
	}
	const FViewEncodeResult Encoded = EncodeViewControl(++VehicleControlSeq, Mode);
	if (!Encoded)
	{
		AppendLog(FString::Printf(TEXT("视角控制编码失败：%s"), UTF8_TO_TCHAR(Encoded.ErrorMessage.c_str())));
		return;
	}
	const FString Channel = Label(kViewControlChannel);
	if (Transport->SendData(SessionId, TCHAR_TO_UTF8(*Channel), Encoded.Payload.data(), Encoded.Payload.size()))
	{
		ViewModes.Add(static_cast<int32>(SessionId), Mode);
		AppendLog(FString::Printf(TEXT("切换视角：%s"), UTF8_TO_TCHAR(ViewModeName(Mode))));
	}
	else
	{
		AppendLog(TEXT("切换视角失败：数据通道不可用"));
	}
}

EViewMode URtcConsoleSubsystem::GetViewMode(int32 SessionId) const
{
	if (const EViewMode* Found = ViewModes.Find(SessionId))
	{
		return *Found;
	}
	return EViewMode::Binocular;
}

void URtcConsoleSubsystem::TogglePixelInterleave()
{
	bPixelInterleave = !bPixelInterleave;
	AppendLog(FString::Printf(TEXT("像素交错显示：%s"), bPixelInterleave ? TEXT("开") : TEXT("关")));
}

FString URtcConsoleSubsystem::MakeStreamKey(int32 SessionId, const FString& SourceId) const
{
	return FString::Printf(TEXT("%d:%s"), SessionId, *SourceId);
}

const FConsoleStreamView* URtcConsoleSubsystem::FindStream(int32 SessionId, const FString& SourceId) const
{
	if (SessionId == 0)
	{
		return nullptr;
	}
	return Streams.Find(MakeStreamKey(SessionId, SourceId));
}

// ---------------------------------------------------------------------------
// 接管与车辆控制
// ---------------------------------------------------------------------------
bool URtcConsoleSubsystem::IsControlTargetReady() const
{
	return ControlTargets.IsSelectedTargetReady();
}

void URtcConsoleSubsystem::BeginTakeover()
{
	if (bTakeoverActive)
	{
		return;
	}
	if (ViewedSession == 0 || !IsBoundSession(ViewedSession))
	{
		AppendLog(TEXT("无法接管：当前设备控制链路尚未就绪"));
		return;
	}
	const std::vector<uint32_t> Targets = ControlTargets.AvailableTargets();
	const uint32_t Session = static_cast<uint32_t>(ViewedSession);
	if (std::find(Targets.begin(), Targets.end(), Session) == Targets.end())
	{
		AppendLog(TEXT("无法接管：当前设备控制链路尚未就绪"));
		return;
	}
	if (ControlTargets.SelectTarget(Session) && ControlTargets.IsSelectedTargetReady())
	{
		ClearVehicleInput();
		if (SendDriveCommand(true))
		{
			bTakeoverActive = true;
			bControlEnabled = true;
			AppendLog(FString::Printf(TEXT("已进入接管状态，设备：%d"), ViewedSession));
		}
	}
}

void URtcConsoleSubsystem::EndTakeover(bool bEmergency)
{
	if (!bTakeoverActive)
	{
		return;
	}
	DogActions.StopForDisconnect([this](EDogActionType Action, float Speed, bool bLogSuccess)
	{
		return SendDogAction(Action, Speed, bLogSuccess);
	});
	if (bEmergency)
	{
		EmergencyStop();
	}
	else
	{
		ClearVehicleInput();
		MergedInput = FConsoleControlInput();
	}
	SendDriveCommand(true);
	bControlEnabled = false;
	ClearVehicleInput();
	AppendLog(TEXT("已退出接管"));
}

void URtcConsoleSubsystem::EmergencyStop()
{
	KeyboardInput = FConsoleControlInput();
	GamepadInput = FConsoleControlInput();
	MergedInput = FConsoleControlInput();
	MergedInput.bEmergencyStop = true;
}

void URtcConsoleSubsystem::RequestGear(EGear Gear)
{
	if (!IsBoundSession(ViewedSession))
	{
		AppendLog(TEXT("无法切换档位：请先选择设备"));
		return;
	}
	FSetGear Request;
	Request.RequestId = ++GearRequestSeq;
	Request.Gear = Gear;
	const FEncodeResult Encoded = EncodeSetGear(VehicleControlSeq++, Request);
	if (!Encoded)
	{
		AppendLog(FString::Printf(TEXT("档位指令编码失败：%s"), UTF8_TO_TCHAR(Encoded.ErrorMessage.c_str())));
		return;
	}
	const FString Channel = Label(kVehicleEventChannel);
	const bool bSent = Transport && Transport->SendData(static_cast<uint32_t>(ViewedSession),
		TCHAR_TO_UTF8(*Channel), Encoded.Payload.data(), Encoded.Payload.size());
	if (bSent)
	{
		PendingRequests.Add(Request.RequestId, FString::Printf(TEXT("gear:%s"), *GearText(Gear)));
		AppendLog(FString::Printf(TEXT("已请求档位：%s"), *GearText(Gear)));
	}
	else
	{
		AppendLog(TEXT("档位指令发送失败：数据通道不可用"));
	}
}

void URtcConsoleSubsystem::RequestGearForward()
{
	RequestGear(EGear::Forward);
}

void URtcConsoleSubsystem::RequestGearNeutral()
{
	RequestGear(EGear::Neutral);
}

void URtcConsoleSubsystem::RequestGearReverse()
{
	RequestGear(EGear::Reverse);
}

void URtcConsoleSubsystem::AdjustThrottle(float Delta)
{
	const float Previous = VehicleThrottle;
	VehicleThrottle = ClampVehicleThrottle(VehicleThrottle + Delta);
	if (!FMath::IsNearlyEqual(Previous, VehicleThrottle))
	{
		AppendLog(FString::Printf(TEXT("油门设定已调整为 %.2f"), VehicleThrottle));
	}
}

float URtcConsoleSubsystem::GetSteeringNormalized() const
{
	const float Range = GetSettings()->SteeringWheelRangeDeg;
	if (Range <= 0.0f)
	{
		return 0.0f;
	}
	return FMath::Clamp(static_cast<float>(SteeringAngleDeg / (Range * 0.5)), -1.0f, 1.0f);
}

bool URtcConsoleSubsystem::SendDogAction(EDogActionType Action, float Speed, bool bLogSuccess)
{
	if (!IsBoundSession(ViewedSession))
	{
		return false;
	}
	FDogAction Request;
	Request.RequestId = ++GearRequestSeq;
	Request.Action = Action;
	Request.Speed = FMath::Clamp(Speed, 0.0f, 1.0f);
	const FEncodeResult Encoded = EncodeDogAction(VehicleControlSeq++, Request);
	if (!Encoded)
	{
		return false;
	}
	const FString Channel = Label(kVehicleEventChannel);
	const bool bSent = Transport && Transport->SendData(static_cast<uint32_t>(ViewedSession),
		TCHAR_TO_UTF8(*Channel), Encoded.Payload.data(), Encoded.Payload.size());
	if (bSent)
	{
		PendingRequests.Add(Request.RequestId,
			FString::Printf(TEXT("dog:%s"), UTF8_TO_TCHAR(DogActionName(Action))));
		if (bLogSuccess)
		{
			AppendLog(FString::Printf(TEXT("机器狗动作：%s"), UTF8_TO_TCHAR(DogActionName(Action))));
		}
	}
	return bSent;
}

void URtcConsoleSubsystem::SetKeyboardInput(const FConsoleControlInput& Input)
{
	KeyboardInput = Input;
}

void URtcConsoleSubsystem::SetGamepadInput(const FConsoleControlInput& Input)
{
	GamepadInput = Input;
}

void URtcConsoleSubsystem::MergeInputs()
{
	if (KeyboardInput.bEmergencyStop || GamepadInput.bEmergencyStop)
	{
		MergedInput = FConsoleControlInput();
		MergedInput.bEmergencyStop = true;
		return;
	}
	if (GamepadInput.bActive)
	{
		MergedInput = GamepadInput;
		return;
	}
	if (KeyboardInput.bActive)
	{
		MergedInput = KeyboardInput;
		return;
	}
	MergedInput = FConsoleControlInput();
}

void URtcConsoleSubsystem::ClearVehicleInput()
{
	bTakeoverActive = false;
	SteeringAngleDeg = 0.0;
	KeyboardInput = FConsoleControlInput();
	GamepadInput = FConsoleControlInput();
	MergedInput = FConsoleControlInput();
}

FDriveCommand URtcConsoleSubsystem::BuildDriveCommand() const
{
	FVehicleControlInput Input;
	Input.bForward = MergedInput.bForward;
	Input.bReverse = MergedInput.bReverse;
	Input.bLeft = MergedInput.bLeft;
	Input.bRight = MergedInput.bRight;
	Input.bEmergencyStop = MergedInput.bEmergencyStop;
	Input.Throttle = VehicleThrottle;
	return MakeVehicleDriveCommand(Input);
}

bool URtcConsoleSubsystem::SendDriveCommand(bool bForceLog)
{
	const uint32_t Target = ControlTargets.SelectedTarget();
	if (!IsBoundSession(static_cast<int32>(Target)))
	{
		if (bForceLog)
		{
			AppendLog(TEXT("无法发送控制：请先选择设备"));
		}
		return false;
	}
	if (!ControlTargets.IsSelectedTargetReady())
	{
		if (bForceLog)
		{
			AppendLog(TEXT("无法发送控制：所选设备尚未就绪"));
		}
		return false;
	}

	const FDriveCommand Command = BuildDriveCommand();
	const FEncodeResult Encoded = EncodeDriveCommand(++VehicleControlSeq, Command);
	if (!Encoded)
	{
		AppendLog(FString::Printf(TEXT("车辆控制编码失败：%s"), UTF8_TO_TCHAR(Encoded.ErrorMessage.c_str())));
		return false;
	}

	const FString Channel = Label(kVehicleControlChannel);
	const bool bSent = Transport && Transport->SendData(Target, TCHAR_TO_UTF8(*Channel),
		Encoded.Payload.data(), Encoded.Payload.size());
	if (!bSent)
	{
		const double Now = FPlatformTime::Seconds();
		if (bForceLog || Now - LastDriveErrorLogSeconds >= 1.0)
		{
			LastDriveErrorLogSeconds = Now;
			AppendLog(TEXT("发送失败：vehicle.control.v1"));
		}
		return false;
	}

	const bool bChanged = !bHasLastCommand ||
		Command.DriveDirection != LastCommand.DriveDirection ||
		Command.SteeringDirection != LastCommand.SteeringDirection ||
		!FMath::IsNearlyEqual(Command.Throttle, LastCommand.Throttle) ||
		!FMath::IsNearlyEqual(Command.Brake, LastCommand.Brake);
	if (bForceLog || bChanged)
	{
		AppendLog(FString::Printf(TEXT("drive seq=%llu dir=%s steer=%s thr=%.2f brake=%.2f"),
			static_cast<unsigned long long>(VehicleControlSeq),
			UTF8_TO_TCHAR(DriveDirectionName(Command.DriveDirection)),
			UTF8_TO_TCHAR(SteeringDirectionName(Command.SteeringDirection)),
			Command.Throttle, Command.Brake));
	}
	LastCommand = Command;
	bHasLastCommand = true;
	return true;
}

FConsoleFeedbackView URtcConsoleSubsystem::GetFeedback(int32 SessionId) const
{
	if (const FConsoleFeedbackView* Found = Feedbacks.Find(SessionId))
	{
		return *Found;
	}
	return FConsoleFeedbackView();
}

bool URtcConsoleSubsystem::IsSlotBound(int32 SessionId) const
{
	return IsBoundSession(SessionId);
}

bool URtcConsoleSubsystem::IsBoundSession(int32 SessionId) const
{
	if (SessionId == 0)
	{
		return false;
	}
	const std::array<FDeviceSlot, 4> Slots = DeviceSlots.Snapshot();
	for (const FDeviceSlot& Slot : Slots)
	{
		if (static_cast<int32>(Slot.SessionId) == SessionId)
		{
			return true;
		}
	}
	return false;
}

FString URtcConsoleSubsystem::GetDeviceLabel(int32 SessionId) const
{
	return FString(UTF8_TO_TCHAR(DeviceSlots.Label(static_cast<uint32_t>(SessionId)).c_str()));
}

// ---------------------------------------------------------------------------
// 叠框与统计
// ---------------------------------------------------------------------------
void URtcConsoleSubsystem::CollectDetectionBoxes(int32 SessionId, const FString& CameraId,
	TArray<FConsoleDetectionBox>& Out) const
{
	const FFusedDetectionView* View = Detections.Find(SessionId);
	if (!View)
	{
		return;
	}
	std::vector<FFusedDetectionView::FSnapshotPtr> Overlays;
	View->GetOverlays(FFusedDetectionView::FClock::now(), Overlays);
	const std::string Wanted = std::string(kCameraUpdatePrefix) + TCHAR_TO_UTF8(*CameraId);
	for (const FFusedDetectionView::FSnapshotPtr& Snapshot : Overlays)
	{
		if (!Snapshot || Snapshot->SourceId != Wanted)
		{
			continue;
		}
		for (const FFusedTarget& Target : Snapshot->Targets)
		{
			FConsoleDetectionBox Box;
			Box.X = Target.X;
			Box.Y = Target.Y;
			Box.Width = Target.Width;
			Box.Height = Target.Height;
			Box.ClassId = static_cast<int32>(Target.ClassId);
			Box.Score = Target.Score;
			Box.TrackId = static_cast<int32>(Target.TrackId);
			Box.CameraId = CameraId;
			Out.Add(Box);
		}
	}
}

void URtcConsoleSubsystem::GetNetStats(TArray<FRtcNetStats>& Out) const
{
	Out.Reset();
	for (const auto& Pair : NetStats)
	{
		Out.Add(Pair.Value);
	}
}

// ---------------------------------------------------------------------------
// 传输层回调（已在游戏线程）
// ---------------------------------------------------------------------------
void URtcConsoleSubsystem::HandleServerState(ERtcServerState State)
{
	ServerState = State;
	if (State != ERtcServerState::Logined)
	{
		DeviceSlots.Clear();
		Detections.Empty();
		ControlTargets.Clear();
		ResetSessionState(true);
	}
	AppendLog(FString::Printf(TEXT("服务器状态：%s"), *ServerStateText(State)));

	if (State == ERtcServerState::Logined && bAutoDemo && Transport)
	{
		return;
	}
	if (State == ERtcServerState::Logined && GetSettings()->bAutoOpenRoom && Transport)
	{
		Transport->OpenRoom(TCHAR_TO_UTF8(*GetSettings()->RoomId));
	}
}

void URtcConsoleSubsystem::HandleP2PState(uint32 SessionId, ERtcP2PState State)
{
	AppendLog(FString::Printf(TEXT("P2P：session=%u state=%s"), SessionId, *P2PStateText(State)));

	if (State == ERtcP2PState::Connected)
	{
		ControlTargets.SetP2PConnected(SessionId, true);
	}
	if (State == ERtcP2PState::Disconnected || State == ERtcP2PState::Closed ||
		State == ERtcP2PState::Failed)
	{
		DeviceSlots.Disconnect(SessionId);
		for (auto It = Streams.CreateIterator(); It; ++It)
		{
			if (It.Value().SessionId == static_cast<int32>(SessionId))
			{
				if (UTexture2D** Texture = StreamTextures.Find(It.Key()))
				{
					if (*Texture)
					{
						(*Texture)->RemoveFromRoot();
					}
					StreamTextures.Remove(It.Key());
				}
				It.RemoveCurrent();
			}
		}
		Feedbacks.Remove(static_cast<int32>(SessionId));
		ViewModes.Remove(static_cast<int32>(SessionId));
		Detections.Remove(static_cast<int32>(SessionId));
		if (ControlTargets.SetP2PConnected(SessionId, false))
		{
			ResetSessionState(true);
		}
	}
}

void URtcConsoleSubsystem::HandleChannelState(uint32 SessionId, const FString& Channel, ERtcChannelState State)
{
	AppendLog(FString::Printf(TEXT("DataChannel：session=%u label=%s state=%d"),
		SessionId, *Channel, static_cast<int32>(State)));

	if (Channel == Label(kVehicleControlChannel))
	{
		ControlTargets.SetControlChannelOpen(SessionId, State == ERtcChannelState::Open);
	}
	if (Channel == Label(kFusedDetectionChannel))
	{
		if (State == ERtcChannelState::Closed)
		{
			Detections.Remove(static_cast<int32>(SessionId));
		}
	}
}

void URtcConsoleSubsystem::HandleMessage(uint32 SessionId, const FString& Channel, const TArray<uint8>& Payload)
{
	if (Payload.Num() == 0)
	{
		return;
	}

	if (Channel == Label(kDeviceIdentityChannel))
	{
		if (Payload.Num() > 64)
		{
			return;
		}
		const std::string RawId(reinterpret_cast<const char*>(Payload.GetData()),
			static_cast<std::size_t>(Payload.Num()));
		const FString DeviceId = FString(UTF8_TO_TCHAR(RawId.c_str()));
		DeviceSlots.Identify(SessionId, TCHAR_TO_UTF8(*DeviceId));
		AppendLog(FString::Printf(TEXT("设备标识：%s session=%u"), *DeviceId, SessionId));
		const uint32_t Selected = ControlTargets.SelectedTarget();
		if (Selected != 0 && !IsBoundSession(static_cast<int32>(Selected)))
		{
			ResetSessionState(true);
		}
		return;
	}

	if (Channel == Label(kFusedDetectionChannel))
	{
		if (Payload.Num() > kMaxFusedBytes)
		{
			return;
		}
		FFusedDetectionView& View = Detections.FindOrAdd(static_cast<int32>(SessionId));
		View.Update(Payload.GetData(), static_cast<std::size_t>(Payload.Num()),
			FFusedDetectionView::FClock::now());
		return;
	}

	if (Channel == Label(kVehicleEventChannel))
	{
		const FDecodeResult Decoded = DecodeEnvelope(Payload.GetData(), static_cast<std::size_t>(Payload.Num()));
		if (!Decoded || Decoded.Envelope.Type != EMessageType::EventAck)
		{
			AppendLog(FString::Printf(TEXT("车辆事件解析失败：%s"), Decoded
				? TEXT("unexpected message type")
				: UTF8_TO_TCHAR(Decoded.ErrorMessage.c_str())));
			return;
		}
		const FEventAck& Ack = Decoded.Envelope.EventAck;
		FString Request;
		if (PendingRequests.RemoveAndCopyValue(Ack.RequestId, Request))
		{
			const FString Result = Ack.bAccepted
				? FString(TEXT("接受"))
				: FString::Printf(TEXT("拒绝（%s）"), UTF8_TO_TCHAR(ErrorCodeName(Ack.ErrorCode)));
			AppendLog(FString::Printf(TEXT("回执 %s：%s"), *Request, *Result));
		}
		else
		{
			AppendLog(FString::Printf(TEXT("回执 request_id=%llu accepted=%d gear=%s"),
				static_cast<unsigned long long>(Ack.RequestId), Ack.bAccepted ? 1 : 0,
				UTF8_TO_TCHAR(GearName(Ack.ActiveGear))));
		}
		return;
	}

	if (Channel == Label(kVehicleStateChannel))
	{
		const FDecodeResult Decoded = DecodeEnvelope(Payload.GetData(), static_cast<std::size_t>(Payload.Num()));
		if (!Decoded || Decoded.Envelope.Type != EMessageType::VehicleState)
		{
			return;
		}
		FConsoleFeedbackView Feedback;
		Feedback.bValid = true;
		Feedback.EnvelopeSeq = Decoded.Envelope.Seq;
		Feedback.Gear = Decoded.Envelope.VehicleState.ActiveGear;
		Feedback.LastDriveSeq = Decoded.Envelope.VehicleState.LastReceivedDriveSeq;
		Feedback.bWatchdogStopped = Decoded.Envelope.VehicleState.bWatchdogStopped;
		Feedback.UpdatedSeconds = FPlatformTime::Seconds();
		Feedbacks.Add(static_cast<int32>(SessionId), Feedback);
		return;
	}

	AppendLog(FString::Printf(TEXT("收到消息 session=%u [%s] %d 字节"), SessionId, *Channel, Payload.Num()));
}

void URtcConsoleSubsystem::HandleFrame(const FRtcVideoFrame& Frame)
{
	++ReceivedVideoFrames;
	if (Frame.Width <= 0 || Frame.Height <= 0 || Frame.Dimension < 4 || Frame.Buffer.empty())
	{
		return;
	}
	const FString SourceId = FString(UTF8_TO_TCHAR(Frame.SourceId.c_str()));
	const FString Key = MakeStreamKey(static_cast<int32>(Frame.SessionId), SourceId);
	FConsoleStreamView& Stream = Streams.FindOrAdd(Key);
	Stream.SourceId = SourceId;
	Stream.SessionId = static_cast<int32>(Frame.SessionId);
	Stream.FrameSeq = Frame.FrameSeq;
	UpdateStreamTexture(Stream, Frame);
	StreamTextures.Add(Key, Stream.Texture);
}

void URtcConsoleSubsystem::UpdateStreamTexture(FConsoleStreamView& Stream, const FRtcVideoFrame& Frame)
{
	const int32 Width = Frame.Width;
	const int32 Height = Frame.Height;
	if (Stream.Texture == nullptr || Stream.Width != Width || Stream.Height != Height)
	{
		if (Stream.Texture)
		{
			Stream.Texture->RemoveFromRoot();
		}
		UTexture2D* Texture = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
		if (!Texture)
		{
			return;
		}
		Texture->SRGB = false;
		Texture->Filter = TF_Bilinear;
		Texture->AddressX = TA_Clamp;
		Texture->AddressY = TA_Clamp;
		Texture->AddToRoot();
		Stream.Texture = Texture;
		Stream.Width = Width;
		Stream.Height = Height;
		Stream.Brush = FSlateBrush();
		Stream.Brush.SetResourceObject(Texture);
		Stream.Brush.ImageSize = FVector2D(Width, Height);
		Stream.Brush.DrawAs = ESlateBrushDrawType::Image;
	}

	const int32 ExpectedBytes = Width * Height * 4;
	if (static_cast<int32>(Frame.Buffer.size()) < ExpectedBytes)
	{
		return;
	}

	// 仅在双目 SBS 源上做像素交错；其它源（环视拼接、单路）保持原样。
	const bool bInterleave = bPixelInterleave && Frame.SourceId == "stereo" && Width >= 2 && (Width % 2) == 0;

	TArray<uint8> Interleaved;
	const uint8* SourceData = Frame.Buffer.data();
	if (bInterleave)
	{
		RasterizeHorizontalInterleave(Frame.Buffer.data(), Width, Height, Interleaved);
		if (Interleaved.Num() < ExpectedBytes)
		{
			return;
		}
		SourceData = Interleaved.GetData();
	}

	FTexture2DMipMap& Mip = Stream.Texture->PlatformData->Mips[0];
	void* Dest = Mip.BulkData.Lock(LOCK_READ_WRITE);
	if (Dest)
	{
		FMemory::Memcpy(Dest, SourceData, ExpectedBytes);
	}
	Mip.BulkData.Unlock();
	Stream.bInterleaved = bInterleave;
	Stream.Texture->UpdateResource();
	Stream.LastUpdateSeconds = FPlatformTime::Seconds();
}

void URtcConsoleSubsystem::HandleAudioFrame(const FRtcAudioFrame& Frame)
{
	++ReceivedAudioFrames;
	// 只播放当前选中设备的音频：模拟端 4 台设备都会发声，全部混进一路会累积 4 倍数据。
	if (ViewedSession == 0 || Frame.SessionId != static_cast<uint32>(ViewedSession))
	{
		return;
	}
	if (Frame.Buffer.empty() || Frame.SampleRate <= 0 || Frame.Channels <= 0)
	{
		return;
	}
	EnsureAudioPlayback(Frame.SampleRate, Frame.Channels);
	if (AudioWave == nullptr)
	{
		return;
	}
	// 控制积压：超过约 1 秒未消费就丢帧，避免音频设备未消费时内存无限增长。
	const int32 MaxQueuedBytes = AudioSampleRate * AudioChannels * 2;
	if (AudioWave->GetAvailableAudioByteCount() > MaxQueuedBytes)
	{
		return;
	}
	AudioWave->QueueAudio(Frame.Buffer.data(), static_cast<int32>(Frame.Buffer.size()));
}

void URtcConsoleSubsystem::EnsureAudioPlayback(int32 SampleRate, int32 Channels)
{
	if (AudioWave != nullptr && AudioSampleRate == SampleRate && AudioChannels == Channels)
	{
		return;
	}
	StopAudio();

	AudioWave = NewObject<USoundWaveProcedural>(this);
	if (AudioWave == nullptr)
	{
		return;
	}
	AudioWave->SetSampleRate(static_cast<uint32>(SampleRate));
	AudioWave->NumChannels = Channels;
	// 4.27 没有 INDEFINITELY_LOOPING_DURATION 宏，用一个足够长的时长，靠持续 QueueAudio 续流。
	AudioWave->Duration = 3600.0f;
	AudioWave->SoundGroup = SOUNDGROUP_Default;
	AudioWave->bLooping = false;
	AudioSampleRate = SampleRate;
	AudioChannels = Channels;

	UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	if (World == nullptr)
	{
		return;
	}
	AudioComponent = UGameplayStatics::SpawnSound2D(World, AudioWave, 1.0f, 1.0f, 0.0f, nullptr, false, false);
	if (AudioComponent != nullptr)
	{
		AudioComponent->Play();
	}
}

void URtcConsoleSubsystem::StopAudio()
{
	if (AudioComponent != nullptr)
	{
		AudioComponent->Stop();
		AudioComponent = nullptr;
	}
	AudioWave = nullptr;
	AudioSampleRate = 0;
	AudioChannels = 0;
}

void URtcConsoleSubsystem::HandleNetStats(const FRtcNetStats& Stats)
{
	const FString Key = FString::Printf(TEXT("%u|%s|%s"), Stats.SessionId,
		UTF8_TO_TCHAR(Stats.SourceId.c_str()), Stats.bInput ? TEXT("out") : TEXT("in"));
	NetStats.Add(Key, Stats);
}

// ---------------------------------------------------------------------------
// 日志与状态重置
// ---------------------------------------------------------------------------
void URtcConsoleSubsystem::AppendLog(const FString& Message)
{
	const FString Line = FString::Printf(TEXT("[%s] %s"),
		*FDateTime::Now().ToString(TEXT("%H:%M:%S")), *Message);
	EventLog.Add(Line);
	if (EventLog.Num() > kMaxLogLines)
	{
		EventLog.RemoveAt(0, EventLog.Num() - kMaxLogLines);
	}
	UE_LOG(LogRtcConsole, Log, TEXT("%s"), *Line);
}

void URtcConsoleSubsystem::ResetSessionState(bool bClearTargets)
{
	ViewedSession = 0;
	bControlEnabled = false;
	bTakeoverActive = false;
	MergedInput = FConsoleControlInput();
	KeyboardInput = FConsoleControlInput();
	GamepadInput = FConsoleControlInput();
	SteeringAngleDeg = 0.0;
	if (bClearTargets)
	{
		ControlTargets.SelectTarget(0);
	}
}

void URtcConsoleSubsystem::ApplySettings()
{
	URtcConsoleSettings* Settings = GetSettings();
	Settings->NormalizeSlots();
	Settings->SaveConfig(CPF_Config, *Settings->GetDefaultConfigFilename());

	ResetSessionState(true);
	InitializeStateFromSettings();
	StartTransport();
	AppendLog(TEXT("设置已应用，传输层已重建"));
}
