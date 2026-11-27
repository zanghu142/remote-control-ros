// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/protocols/vehicle/include/rtc_vehicle_protocol/vehicle_control_protocol.h
//
// 纯 C++ 结构定义，不依赖 UE 类型，便于与车端 edge 逐字节对齐。
// UE 侧只在 RtcConsoleSubsystem 做一次 std::vector <-> TArray 的转换。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dozer
{
namespace console
{

// ---------------------------------------------------------------------------
// 数据通道标签，与 edge / dozer_rtc_sdk 保持一致
// ---------------------------------------------------------------------------
constexpr const char* kVehicleControlChannel = "vehicle.control.v1";
constexpr const char* kVehicleEventChannel = "vehicle.event.v1";
constexpr const char* kVehicleStateChannel = "vehicle.state.v1";
constexpr const char* kDeviceIdentityChannel = "device.identity.v1";
constexpr const char* kFusedDetectionChannel = "perception.fused.v1";
constexpr const char* kViewControlChannel = "video.view_control.v1";

// ---------------------------------------------------------------------------
// 车辆控制协议 rtc_vehicle.proto (proto2)
// ---------------------------------------------------------------------------
constexpr uint32_t kVehicleControlMagic = 0x314c4356u; // "VCL1" 小端
constexpr uint32_t kVehicleControlProtocolMajor = 1;
constexpr uint32_t kVehicleControlProtocolMinor = 0;
constexpr uint32_t kDefaultDriveWatchdogMs = 300;

enum class EMessageType : uint32_t
{
	Unknown = 0,
	DriveCommand = 1,
	SetGear = 2,
	EventAck = 3,
	VehicleState = 4,
	DogAction = 5,
};

enum class EDriveDirection : uint32_t
{
	Stop = 0,
	Forward = 1,
	Reverse = 2,
};

enum class ESteeringDirection : uint32_t
{
	Center = 0,
	Left = 1,
	Right = 2,
};

enum class EGear : uint32_t
{
	Neutral = 0,
	Forward = 1,
	Reverse = 2,
};

enum class EErrorCode : uint32_t
{
	None = 0,
	InvalidArgument = 1,
	InvalidState = 2,
	Internal = 3,
};

enum class EDogActionType : uint32_t
{
	Unknown = 0,
	LateralLeft = 1,
	LateralRight = 2,
	LateralStop = 3,
	Stand = 4,
	LieDown = 5,
};

enum class EDecodeStatus
{
	Ok,
	EmptyPayload,
	DecodeFailed,
	InvalidEnvelope,
	UnsupportedProtocol,
	UnexpectedPayload,
	InvalidField,
};

struct FDriveCommand
{
	EDriveDirection DriveDirection = EDriveDirection::Stop;
	ESteeringDirection SteeringDirection = ESteeringDirection::Center;
	float Throttle = 0.0f;
	float Brake = 0.0f;
};

struct FSetGear
{
	uint64_t RequestId = 0;
	EGear Gear = EGear::Neutral;
};

struct FDogAction
{
	uint64_t RequestId = 0;
	EDogActionType Action = EDogActionType::Unknown;
	float Speed = 0.0f;
};

struct FEventAck
{
	uint64_t RequestId = 0;
	bool bAccepted = false;
	EErrorCode ErrorCode = EErrorCode::None;
	EGear ActiveGear = EGear::Neutral;
};

struct FVehicleState
{
	EGear ActiveGear = EGear::Neutral;
	uint64_t LastReceivedDriveSeq = 0;
	bool bWatchdogStopped = false;
};

struct FVehicleEnvelope
{
	uint64_t Seq = 0;
	EMessageType Type = EMessageType::Unknown;
	FDriveCommand DriveCommand;
	FSetGear SetGear;
	FDogAction DogAction;
	FEventAck EventAck;
	FVehicleState VehicleState;
};

struct FEncodeResult
{
	std::vector<uint8_t> Payload;
	std::string ErrorMessage;
	explicit operator bool() const { return ErrorMessage.empty(); }
};

struct FDecodeResult
{
	EDecodeStatus Status = EDecodeStatus::DecodeFailed;
	FVehicleEnvelope Envelope;
	std::string ErrorMessage;
	explicit operator bool() const { return Status == EDecodeStatus::Ok; }
};

struct FValidationResult
{
	bool bValid = false;
	std::string ErrorMessage;
	explicit operator bool() const { return bValid; }
};

// ---------------------------------------------------------------------------
// 视频视角控制协议：20 字节定长小端帧
// magic(u32) major(u16) minor(u16) seq(u64) enable_view(u32)
// ---------------------------------------------------------------------------
constexpr uint32_t kViewControlMagic = 0x31435656u;
constexpr uint16_t kViewControlProtocolMajor = 1;
constexpr uint16_t kViewControlProtocolMinor = 1;

enum class EViewMode : uint32_t
{
	Unknown = 0,
	Binocular = 1,
	Surround = 2,
	SurroundFront = 3,
	SurroundRear = 4,
	SurroundLeft = 5,
	SurroundRight = 6,
};

// ---------------------------------------------------------------------------
// 融合检测（perception.fused.v1）
// ---------------------------------------------------------------------------
constexpr std::size_t kMaxFusedSnapshotBytes = 16 * 1024;
constexpr const char* kCameraUpdatePrefix = "camera:";
constexpr int kDetectionSnapshotTtlMs = 500;

struct FFusedTarget
{
	uint32_t ClassId = 0;
	float Score = 0.0f;
	float X = 0.0f;
	float Y = 0.0f;
	float Width = 0.0f;
	float Height = 0.0f;
	bool bHasTrackId = false;
	uint32_t TrackId = 0;
	bool bHas3D = false;
	std::string CameraSourceId;
	std::string RadarSourceId;
	uint32_t RadarSensorId = 0;
	uint32_t RadarObjectId = 0;
	float PositionX = 0.0f;
	float PositionY = 0.0f;
	float PositionZ = 0.0f;
	float VelocityX = 0.0f;
	float VelocityY = 0.0f;
	float VelocityZ = 0.0f;
	float RadarRcs = 0.0f;
};

struct FFusedSnapshot
{
	uint64_t Sequence = 0;
	int64_t CaptureTimeNs = 0;
	std::string FrameId;
	std::string SourceId;
	uint64_t FrameSeq = 0;
	uint32_t ImageWidth = 0;
	uint32_t ImageHeight = 0;
	std::vector<FFusedTarget> Targets;
};

} // namespace console
} // namespace dozer
