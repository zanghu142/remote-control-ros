// Copyright (c) 2026.
// RtcConsoleSubsystem 是 dozer_rtc_console/src/app/main.cpp 里 RtcConsoleApp 的对应物：
// 持有传输层、房间/设备状态、车辆控制状态机、视频纹理与事件日志。
// UMG 界面（UConsoleRootWidget / UDeviceCardWidget …）只读它的状态、调用它的请求函数，
// 不直接碰传输层。
#pragma once

#include "CoreMinimal.h"
#include "Core/ConsoleTypes.h"
#include "Core/DeviceSlots.h"
#include "Core/FusedDetection.h"
#include "Core/VehicleInput.h"
#include "Rtc/RtcTransport.h"
#include "Styling/SlateBrush.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Tickable.h"

#include <map>
#include <memory>

#include "RtcConsoleSubsystem.generated.h"

class UTexture2D;
class URtcConsoleSettings;
class USoundWaveProcedural;
class UAudioComponent;

// UCLASS 头文件必须位于全局命名空间，这里把协议层类型引入全局作用域。
using dozer::console::EDogActionType;
using dozer::console::EGear;
using dozer::console::EViewMode;
using dozer::console::ERtcChannelState;
using dozer::console::ERtcP2PState;
using dozer::console::ERtcServerState;
using dozer::console::FDeviceSlotRegistry;
using dozer::console::FDriveCommand;
using dozer::console::FFusedDetectionView;
using dozer::console::FGamepadDogActionState;
using dozer::console::FRtcNetStats;
using dozer::console::FRtcVideoFrame;
using dozer::console::FRtcAudioFrame;
using dozer::console::FVehicleControlTargetRegistry;
using dozer::console::IRtcTransport;

// 一帧视频对应的 UE 纹理与 Slate 笔刷（笔刷只在纹理变化时重建）。
struct FConsoleStreamView
{
	UTexture2D* Texture = nullptr;
	FSlateBrush Brush;
	FString SourceId;
	int32 SessionId = 0;
	int32 Width = 0;
	int32 Height = 0;
	uint64 FrameSeq = 0;
	// 当前纹理是否是「左右像素交错」重排后的内容（此时按单眼宽高比显示）。
	bool bInterleaved = false;
	double LastUpdateSeconds = 0.0;
};

struct FConsoleSlotView
{
	FString DeviceId;
	int32 SessionId = 0;
	bool bConflict = false;
	bool bOnline = false;
	bool bHasVideo = false;
	FString StatusText;
};

struct FConsoleFeedbackView
{
	bool bValid = false;
	uint64 EnvelopeSeq = 0;
	EGear Gear = EGear::Neutral;
	uint64 LastDriveSeq = 0;
	bool bWatchdogStopped = true;
	double UpdatedSeconds = 0.0;
};

struct FConsoleDetectionBox
{
	float X = 0.0f;
	float Y = 0.0f;
	float Width = 0.0f;
	float Height = 0.0f;
	int32 ClassId = 0;
	float Score = 0.0f;
	int32 TrackId = 0;
	FString CameraId;
};

struct FConsoleControlInput
{
	bool bActive = false;
	bool bForward = false;
	bool bReverse = false;
	bool bLeft = false;
	bool bRight = false;
	bool bEmergencyStop = false;
};

UCLASS()
class DOZERRTCCONSOLE_API URtcConsoleSubsystem : public UGameInstanceSubsystem, public FTickableGameObject
{
	GENERATED_BODY()

public:
	// ---- USubsystem ----
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	// ---- FTickableGameObject ----
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override { return bInitialized; }
	virtual TStatId GetStatId() const override;

	// ---- 设置 ----
	URtcConsoleSettings* GetSettings() const;
	// 应用当前设置：保存 ini、重建传输层（设备槽位/服务器地址改变时需要）。
	void ApplySettings();

	// ---- 房间会话（对应 RtcOpenRoom / RtcCloseRoom / RtcLeaveRoom）----
	UFUNCTION(BlueprintCallable, Category = "Console|Room")
	void RequestOpenRoom();
	UFUNCTION(BlueprintCallable, Category = "Console|Room")
	void RequestCloseRoom();
	UFUNCTION(BlueprintCallable, Category = "Console|Room")
	void RequestQueryRooms();
	UFUNCTION(BlueprintCallable, Category = "Console|Room")
	void RequestJoinRoom();
	UFUNCTION(BlueprintCallable, Category = "Console|Room")
	void RequestLeaveRoom();
	const TArray<FString>& GetRooms() const { return Rooms; }
	int32 GetSelectedRoomIndex() const { return SelectedRoomIndex; }
	void SetSelectedRoomIndex(int32 Index);

	ERtcServerState GetServerState() const { return ServerState; }
	FString GetServerStateText() const;
	int32 GetViewedSession() const { return ViewedSession; }

	// ---- 设备与画面 ----
	TArray<FConsoleSlotView> BuildSlotViews() const;
	UFUNCTION(BlueprintCallable, Category = "Console|Device")
	void SelectSlot(int32 SlotIndex);
	// 点击某一路“全屏”时把选择切到该路：若已经是该路则不动（避免 SelectSlot 的再次点击取消选择）。
	void SelectSlotForFullscreen(int32 SlotIndex);
	UFUNCTION(BlueprintCallable, Category = "Console|Device")
	void ToggleViewMode();
	void RequestViewMode(uint32 SessionId, EViewMode Mode);
	EViewMode GetViewMode(int32 SessionId) const;
	// 左右像素交错显示（原实现 toggle_interleave）：把双目 SBS 帧重排成逐列交替的单眼画面。
	UFUNCTION(BlueprintCallable, Category = "Console|Device")
	void TogglePixelInterleave();
	UFUNCTION(BlueprintPure, Category = "Console|Device")
	bool IsPixelInterleave() const { return bPixelInterleave; }
	const FConsoleStreamView* FindStream(int32 SessionId, const FString& SourceId) const;
	bool IsAnyStreamAvailable() const { return Streams.Num() > 0; }

	// ---- 接管与车辆控制 ----
	UFUNCTION(BlueprintPure, Category = "Console|Vehicle")
	bool IsTakeoverActive() const { return bTakeoverActive; }
	bool IsControlTargetReady() const;
	int32 GetControlTargetSession() const { return static_cast<int32>(ControlTargets.SelectedTarget()); }
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle")
	void BeginTakeover();
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle")
	void EndTakeover(bool bEmergencyStop);
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle")
	void EmergencyStop();
	void RequestGear(EGear Gear);
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle") void RequestGearForward();
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle") void RequestGearNeutral();
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle") void RequestGearReverse();
	UFUNCTION(BlueprintCallable, Category = "Console|Vehicle")
	void AdjustThrottle(float Delta);
	UFUNCTION(BlueprintPure, Category = "Console|Vehicle")
	float GetThrottle() const { return VehicleThrottle; }
	double GetSteeringAngleDeg() const { return SteeringAngleDeg; }
	float GetSteeringNormalized() const;
	uint64 GetLastDriveSeq() const { return VehicleControlSeq; }
	bool SendDogAction(EDogActionType Action, float Speed, bool bLogSuccess);

	// 输入：键盘/手柄分别上报，子系统按原逻辑合并（急停优先、手柄优先）。
	void SetKeyboardInput(const FConsoleControlInput& Input);
	void SetGamepadInput(const FConsoleControlInput& Input);

	FConsoleFeedbackView GetFeedback(int32 SessionId) const;
	bool IsSlotBound(int32 SessionId) const;
	FString GetDeviceLabel(int32 SessionId) const;

	// ---- 叠框与统计 ----
	void CollectDetectionBoxes(int32 SessionId, const FString& CameraId, TArray<FConsoleDetectionBox>& Out) const;
	void GetNetStats(TArray<FRtcNetStats>& Out) const;
	uint64 GetReceivedVideoFrames() const { return ReceivedVideoFrames; }
	uint64 GetReceivedAudioFrames() const { return ReceivedAudioFrames; }

	// ---- 日志 ----
	const TArray<FString>& GetLog() const { return EventLog; }
	void AppendLog(const FString& Message);

	// ---- 测试/调试 ----
	bool IsMockTransport() const { return bUsingMockTransport; }
	// 命令行加 -RtcAutoDemo 时自动开房+接管+发档位/油门/视角，用于无人值守冒烟测试。
	bool IsAutoDemo() const { return bAutoDemo; }

private:
	void StartTransport();
	void StopTransport();
	void BindTransportCallbacks();
	void InitializeStateFromSettings();

	void HandleServerState(ERtcServerState State);
	void HandleP2PState(uint32 SessionId, ERtcP2PState State);
	void HandleChannelState(uint32 SessionId, const FString& Label, ERtcChannelState State);
	void HandleMessage(uint32 SessionId, const FString& Label, const TArray<uint8>& Payload);
	void HandleFrame(const FRtcVideoFrame& Frame);
	void HandleNetStats(const FRtcNetStats& Stats);
	void HandleAudioFrame(const FRtcAudioFrame& Frame);

	void TickControl(double NowSeconds);
	void TickAutoDemo(double NowSeconds);
	void UpdateStreamTexture(FConsoleStreamView& Stream, const FRtcVideoFrame& Frame);

	// 远端音频回放（USoundWaveProcedural）。采样率/声道变化时重建播放对象。
	void EnsureAudioPlayback(int32 SampleRate, int32 Channels);
	void StopAudio();

	bool SendDriveCommand(bool bForceLog);
	FDriveCommand BuildDriveCommand() const;
	void MergeInputs();
	void ClearVehicleInput();
	void ResetSessionState(bool bClearTargets);

	bool IsBoundSession(int32 SessionId) const;
	FString MakeStreamKey(int32 SessionId, const FString& SourceId) const;
	void EnqueueEvent(TFunction<void()>&& Event);
	void DrainEvents();

	std::unique_ptr<IRtcTransport> Transport;

	UPROPERTY()
	TMap<FString, UTexture2D*> StreamTextures;

	UPROPERTY(Transient)
	USoundWaveProcedural* AudioWave = nullptr;

	UPROPERTY(Transient)
	UAudioComponent* AudioComponent = nullptr;

	TMap<FString, FConsoleStreamView> Streams;
	TMap<int32, FConsoleFeedbackView> Feedbacks;
	TMap<int32, FFusedDetectionView> Detections;
	TMap<int32, EViewMode> ViewModes;
	TMap<FString, FRtcNetStats> NetStats;

	TArray<FString> Rooms;
	TArray<FString> EventLog;
	TArray<FRtcNetStats> NetStatsSnapshot;

	ERtcServerState ServerState = ERtcServerState::Disconnected;
	int32 SelectedRoomIndex = 0;
	int32 ViewedSession = 0;
	bool bInitialized = false;
	bool bUsingMockTransport = true;
	bool bPixelInterleave = false;
	bool bAutoDemo = false;
	int32 AutoDemoStep = 0;
	double AutoDemoStepSeconds = 0.0;
	bool bAnyDeviceOnline = false;

	// 事件队列：传输层回调可能来自其他线程，统一搬到游戏线程处理
	TArray<TFunction<void()>> PendingEvents;
	FCriticalSection EventsMutex;
	FCriticalSection StatsMutex;

	// 车辆控制状态
	FVehicleControlTargetRegistry ControlTargets;
	FGamepadDogActionState DogActions;
	FDeviceSlotRegistry DeviceSlots;
	FConsoleControlInput KeyboardInput;
	FConsoleControlInput GamepadInput;
	FConsoleControlInput MergedInput;
	bool bTakeoverActive = false;
	bool bControlEnabled = false;
	bool bHasLastCommand = false;
	FDriveCommand LastCommand;
	uint64 VehicleControlSeq = 0;
	uint64 GearRequestSeq = 1000;
	double LastDriveSentSeconds = 0.0;
	double LastDriveErrorLogSeconds = -100.0;
	float VehicleThrottle = 0.0f;
	double SteeringAngleDeg = 0.0;
	uint64 ReceivedVideoFrames = 0;
	uint64 ReceivedAudioFrames = 0;
	int32 AudioSampleRate = 0;
	int32 AudioChannels = 0;
	uint64 LastTickMs = 0;
	double StartSeconds = 0.0;
	TMap<uint64, FString> PendingRequests;
};
