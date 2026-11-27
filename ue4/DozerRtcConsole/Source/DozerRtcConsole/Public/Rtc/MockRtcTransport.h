// Copyright (c) 2026.
// 模拟端：没有信令服务器 / 没有实车时，用它在本地模拟 4 台 edge。
// 它按真实协议的字节格式发送 device.identity.v1、vehicle.state.v1、
// perception.fused.v1，并解析操作台下发的 vehicle.control.v1 / vehicle.event.v1，
// 因此 UI、状态机、编解码都能被真实验证。
#pragma once

#include "Rtc/RtcTransport.h"

#include <cstdint>
#include <string>
#include <vector>

#include "Core/ConsoleTypes.h"
#include "Core/VehicleProtocol.h"

namespace dozer
{
namespace console
{

class FMockRtcTransport : public IRtcTransport
{
public:
	void Start(const FRtcConfig& Config) override;
	void Shutdown() override;
	void Tick(float DeltaSeconds) override;

	void OpenRoom(const std::string& RoomId) override;
	void CloseRoom(const std::string& RoomId) override;
	void QueryRooms() override;
	void JoinRoom(const std::string& RoomId) override;
	void LeaveRoom() override;

	bool SendData(uint32_t SessionId, const std::string& Label, const uint8_t* Data,
		std::size_t Size) override;
	void SetVideoSource(const std::string& SourceId) override;

private:
	struct FDevice
	{
		std::string DeviceId;
		uint32_t SessionId = 0;
		bool bOnline = false;
		uint64_t JoinAtMs = 0;
		float Phase = 0.0f;
		EGear Gear = EGear::Neutral;
		uint64_t LastDriveSeq = 0;
		float Throttle = 0.0f;
		FDriveCommandGate Gate{kDefaultDriveWatchdogMs};
		uint64_t NextFrameMs = 0;
		uint64_t NextStateMs = 0;
		uint64_t NextFusedMs = 0;
		uint64_t NextAudioMs = 0;
		float AudioPhase = 0.0f;
		uint64_t StateSeq = 0;
		uint64_t FusedSeq = 0;
		uint64_t LastStatsMs = 0;
		uint64_t FramesSent = 0;
		uint8_t TintB = 0;
		uint8_t TintG = 0;
		uint8_t TintR = 0;
	};

	void ConnectDevices(uint64_t NowMs);
	void DisconnectDevices();
	void TickDevice(FDevice& Device, uint64_t NowMs, float DeltaSeconds);
	void EmitDeviceState(FDevice& Device, uint64_t NowMs);
	void EmitFusedDetections(FDevice& Device, uint64_t NowMs);
	void EmitFrames(FDevice& Device, uint64_t NowMs);
	void EmitAudioFrames(FDevice& Device, uint64_t NowMs);
	void EmitNetStats(FDevice& Device, uint64_t NowMs);
	void HandleDriveCommand(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs);
	void HandleSetGear(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs);
	void HandleDogAction(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs);
	void SendAck(FDevice& Device, uint64_t RequestId, bool bAccepted, EErrorCode Code, uint64_t NowMs);

	FRtcConfig Config;
	bool bStarted = false;
	bool bLoggedIn = false;
	bool bRoomOpen = false;
	std::string RoomId;
	std::string ViewSource = "stereo";
	uint64_t ElapsedMs = 0;
	uint64_t LoginAtMs = 500;
	std::vector<FDevice> Devices;
};

} // namespace console
} // namespace dozer
