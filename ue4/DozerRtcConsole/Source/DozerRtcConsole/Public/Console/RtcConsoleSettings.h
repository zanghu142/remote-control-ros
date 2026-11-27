// Copyright (c) 2026.
// 对应 src/system/dozer_bringup/config/rtc_console/rtc.cfg + console.cfg。
// UE 侧改用 DefaultGame.ini（[DozerRtcConsole.RtcConsoleSettings]）保存，
// 字段含义与原 JSON 一致，输出目录里附带了等价的 cfg 供对照。
#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "RtcConsoleSettings.generated.h"

UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "RTC Console"))
class DOZERRTCCONSOLE_API URtcConsoleSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	URtcConsoleSettings();

	// 房间名，对应 console.cfg: room
	UPROPERTY(Config, EditAnywhere, Category = "Console")
	FString RoomId = TEXT("test1");

	// 对应 console.cfg: auto_open_room
	UPROPERTY(Config, EditAnywhere, Category = "Console")
	bool bAutoOpenRoom = false;

	// 对应 console.cfg: device_slots
	UPROPERTY(Config, EditAnywhere, Category = "Console")
	TArray<FString> DeviceSlots;

	// 对应 console.cfg: steering.wheel_range_deg
	UPROPERTY(Config, EditAnywhere, Category = "Console", meta = (ClampMin = "90.0", ClampMax = "1440.0"))
	float SteeringWheelRangeDeg = 900.0f;

	// 默认订阅的视频源，对应 rtc.cfg: resolution_limit 中的 stereo
	UPROPERTY(Config, EditAnywhere, Category = "Console")
	FString VideoSource = TEXT("stereo");

	// 对应 rtc.cfg: api_server
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	FString ApiServer = TEXT("120.55.189.142:9090");

	// 对应 rtc.cfg: signaling_server
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	FString SignalingServer = TEXT("120.55.189.142:9090/signaling");

	// 对应 rtc.cfg: LAN
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	bool bLan = false;

	// 未接入 vtsrtc 时使用内置模拟端（4 台虚拟 edge），便于离线验证 UI 与协议
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	bool bUseMockTransport = true;

	// vtsrtc 的 rtc.cfg 路径；留空则按 ApiServer/SignalingServer/LAN 自动生成到 Saved 目录。
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	FString VtsRtcConfigPath;

	// vtsrtc 动态库路径（如 vtsrtc.dll）；留空则自动搜索 exe 目录 / 工程目录 / Binaries/Win64，
	// 也支持环境变量 DOZER_VTSRTC_DLL。仅当 bUseMockTransport=False 时使用。
	UPROPERTY(Config, EditAnywhere, Category = "RTC")
	FString VtsRtcLibraryPath;

	// 32 位十六进制颜色有点多余，这里只保留控制台强调色，方便改主题
	UPROPERTY(Config, EditAnywhere, Category = "Appearance")
	FLinearColor AccentColor = FLinearColor(0.24f, 0.78f, 0.68f, 1.0f);

	virtual FName GetCategoryName() const override { return TEXT("Game"); }

	// 保证 DeviceSlots 至少有 4 项且都是合法设备名。
	void NormalizeSlots();
};
