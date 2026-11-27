// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/protocols/vehicle/src/vehicle_control_protocol.cpp
//
// 原实现依赖 nanopb 生成代码；UE 工程不引入 protobuf 运行时，
// 这里按 rtc_vehicle.proto 的字段编号手写 protobuf wire format，
// 与 edge 端 nanopb 产生/接受的字节完全一致（proto2，字段全为 optional）。
#pragma once

#include "Core/ConsoleTypes.h"

namespace dozer
{
namespace console
{

FEncodeResult EncodeDriveCommand(uint64_t Seq, const FDriveCommand& Command);
FEncodeResult EncodeSetGear(uint64_t Seq, const FSetGear& SetGear);
FEncodeResult EncodeDogAction(uint64_t Seq, const FDogAction& DogAction);
FEncodeResult EncodeEventAck(uint64_t Seq, const FEventAck& EventAck);
FEncodeResult EncodeVehicleState(uint64_t Seq, const FVehicleState& State);

FDecodeResult DecodeEnvelope(const uint8_t* Data, std::size_t Size);
FDecodeResult DecodeEnvelope(const std::vector<uint8_t>& Payload);

FValidationResult ValidateDriveCommand(const FDriveCommand& Command);
FValidationResult ValidateSetGear(const FSetGear& SetGear);
FValidationResult ValidateDogAction(const FDogAction& DogAction);

const char* MessageTypeName(EMessageType Type);
const char* GearName(EGear Gear);
const char* DriveDirectionName(EDriveDirection Direction);
const char* SteeringDirectionName(ESteeringDirection Direction);
const char* DogActionName(EDogActionType Action);
const char* ErrorCodeName(EErrorCode Code);

// ---------------------------------------------------------------------------
// 设备侧驾驶指令闸门：序号单调 + 看门狗。
// 操作台不直接使用，模拟 edge 用它验证下发帧的序号与心跳间隔。
// ---------------------------------------------------------------------------
enum class EDriveReceiveStatus
{
	Accepted,
	NotStarted,
	DuplicateOrOutOfOrder,
	InvalidCommand,
	WatchdogExpired,
};

struct FDriveReceiveResult
{
	EDriveReceiveStatus Status = EDriveReceiveStatus::NotStarted;
	bool bShouldStop = true;
	std::string ErrorMessage;
};

class FDriveCommandGate
{
public:
	explicit FDriveCommandGate(uint32_t WatchdogMs = kDefaultDriveWatchdogMs);

	void Start(uint64_t NowMs);
	void Stop();
	FDriveReceiveResult Accept(uint64_t Seq, const FDriveCommand& Command, uint64_t NowMs);
	// 看门狗停车后仅用更大的合法序号恢复，不重置历史序号。
	FDriveReceiveResult Recover(uint64_t Seq, const FDriveCommand& Command, uint64_t NowMs);
	bool PollWatchdog(uint64_t NowMs);

	bool bStarted() const { return StartedFlag; }
	bool bWatchdogStopped() const { return WatchdogStoppedFlag; }
	uint64_t LastReceivedSeq() const { return LastReceivedSeqValue; }

private:
	uint32_t WatchdogMs = kDefaultDriveWatchdogMs;
	bool StartedFlag = false;
	bool WatchdogStoppedFlag = true;
	bool bHasReceivedDrive = false;
	uint64_t LastReceivedSeqValue = 0;
	uint64_t LastValidCommandMs = 0;
};

} // namespace console
} // namespace dozer
