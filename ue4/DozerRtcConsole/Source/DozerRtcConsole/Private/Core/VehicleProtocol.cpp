// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/protocols/vehicle/src/vehicle_control_protocol.cpp
#include "Core/VehicleProtocol.h"

#include <cmath>
#include <cstring>

namespace dozer
{
namespace console
{
namespace
{

// protobuf wire type
constexpr uint32_t kWireVarint = 0;
constexpr uint32_t kWireFixed64 = 1;
constexpr uint32_t kWireLengthDelimited = 2;
constexpr uint32_t kWireFixed32 = 5;

bool IsFinite(float Value)
{
	return std::isfinite(Value) != 0;
}

std::string FieldError(const char* Field, const char* Reason)
{
	return std::string(Field) + ": " + Reason;
}

void WriteVarint(std::vector<uint8_t>& Out, uint64_t Value)
{
	while (Value >= 0x80)
	{
		Out.push_back(static_cast<uint8_t>((Value & 0x7f) | 0x80));
		Value >>= 7;
	}
	Out.push_back(static_cast<uint8_t>(Value));
}

void WriteTag(std::vector<uint8_t>& Out, uint32_t Field, uint32_t WireType)
{
	WriteVarint(Out, (static_cast<uint64_t>(Field) << 3) | WireType);
}

void WriteEnumField(std::vector<uint8_t>& Out, uint32_t Field, uint32_t Value)
{
	WriteTag(Out, Field, kWireVarint);
	WriteVarint(Out, Value);
}

void WriteUInt64Field(std::vector<uint8_t>& Out, uint32_t Field, uint64_t Value)
{
	WriteTag(Out, Field, kWireVarint);
	WriteVarint(Out, Value);
}

void WriteBoolField(std::vector<uint8_t>& Out, uint32_t Field, bool bValue)
{
	WriteTag(Out, Field, kWireVarint);
	WriteVarint(Out, bValue ? 1u : 0u);
}

void WriteFloatField(std::vector<uint8_t>& Out, uint32_t Field, float Value)
{
	WriteTag(Out, Field, kWireFixed32);
	uint32_t Bits = 0;
	std::memcpy(&Bits, &Value, sizeof(Bits));
	for (int32_t Index = 0; Index < 4; ++Index)
	{
		Out.push_back(static_cast<uint8_t>((Bits >> (8 * Index)) & 0xffu));
	}
}

void WriteMessageField(std::vector<uint8_t>& Out, uint32_t Field, const std::vector<uint8_t>& Payload)
{
	WriteTag(Out, Field, kWireLengthDelimited);
	WriteVarint(Out, static_cast<uint64_t>(Payload.size()));
	Out.insert(Out.end(), Payload.begin(), Payload.end());
}

// ---------------------------------------------------------------------------
// 解码器
// ---------------------------------------------------------------------------
class FReader
{
public:
	FReader(const uint8_t* InData, std::size_t InSize)
		: Data(InData), Size(InSize)
	{
	}

	bool Eof() const { return Pos >= Size; }
	std::size_t Remaining() const { return Pos < Size ? Size - Pos : 0; }

	bool ReadVarint(uint64_t& Out)
	{
		uint64_t Result = 0;
		int32_t Shift = 0;
		while (Pos < Size && Shift < 64)
		{
			const uint8_t Byte = Data[Pos++];
			Result |= static_cast<uint64_t>(Byte & 0x7fu) << Shift;
			if ((Byte & 0x80u) == 0)
			{
				Out = Result;
				return true;
			}
			Shift += 7;
		}
		return false;
	}

	bool ReadFixed32(uint32_t& Out)
	{
		if (Remaining() < 4)
		{
			return false;
		}
		Out = static_cast<uint32_t>(Data[Pos]) |
			(static_cast<uint32_t>(Data[Pos + 1]) << 8) |
			(static_cast<uint32_t>(Data[Pos + 2]) << 16) |
			(static_cast<uint32_t>(Data[Pos + 3]) << 24);
		Pos += 4;
		return true;
	}

	bool ReadFloat(float& Out)
	{
		uint32_t Bits = 0;
		if (!ReadFixed32(Bits))
		{
			return false;
		}
		std::memcpy(&Out, &Bits, sizeof(Out));
		return true;
	}

	bool ReadLengthDelimited(const uint8_t*& OutData, std::size_t& OutSize)
	{
		uint64_t Length = 0;
		if (!ReadVarint(Length))
		{
			return false;
		}
		if (Length > Remaining())
		{
			return false;
		}
		OutData = Data + Pos;
		OutSize = static_cast<std::size_t>(Length);
		Pos += static_cast<std::size_t>(Length);
		return true;
	}

	bool ReadTag(uint32_t& OutField, uint32_t& OutWireType)
	{
		uint64_t Key = 0;
		if (!ReadVarint(Key) || Key == 0)
		{
			return false;
		}
		OutField = static_cast<uint32_t>(Key >> 3);
		OutWireType = static_cast<uint32_t>(Key & 0x7u);
		if (OutField == 0)
		{
			return false;
		}
		return true;
	}

	bool SkipField(uint32_t WireType)
	{
		switch (WireType)
		{
		case kWireVarint:
		{
			uint64_t Ignored = 0;
			return ReadVarint(Ignored);
		}
		case kWireFixed64:
		{
			if (Remaining() < 8)
			{
				return false;
			}
			Pos += 8;
			return true;
		}
		case kWireLengthDelimited:
		{
			const uint8_t* Ignored = nullptr;
			std::size_t IgnoredSize = 0;
			return ReadLengthDelimited(Ignored, IgnoredSize);
		}
		case kWireFixed32:
		{
			if (Remaining() < 4)
			{
				return false;
			}
			Pos += 4;
			return true;
		}
		default:
			return false;
		}
	}

private:
	const uint8_t* Data = nullptr;
	std::size_t Size = 0;
	std::size_t Pos = 0;
};

bool IsKnownMessageType(EMessageType Type)
{
	return Type == EMessageType::DriveCommand || Type == EMessageType::SetGear ||
		Type == EMessageType::EventAck || Type == EMessageType::VehicleState ||
		Type == EMessageType::DogAction;
}

bool IsKnownDriveDirection(EDriveDirection Direction)
{
	return Direction == EDriveDirection::Stop || Direction == EDriveDirection::Forward ||
		Direction == EDriveDirection::Reverse;
}

bool IsKnownSteeringDirection(ESteeringDirection Direction)
{
	return Direction == ESteeringDirection::Center || Direction == ESteeringDirection::Left ||
		Direction == ESteeringDirection::Right;
}

bool IsKnownGear(EGear Gear)
{
	return Gear == EGear::Neutral || Gear == EGear::Forward || Gear == EGear::Reverse;
}

bool IsKnownErrorCode(EErrorCode Code)
{
	return Code == EErrorCode::None || Code == EErrorCode::InvalidArgument ||
		Code == EErrorCode::InvalidState || Code == EErrorCode::Internal;
}

bool IsKnownDogActionType(EDogActionType Action)
{
	return Action == EDogActionType::LateralLeft || Action == EDogActionType::LateralRight ||
		Action == EDogActionType::LateralStop || Action == EDogActionType::Stand ||
		Action == EDogActionType::LieDown;
}

FDecodeResult DecodeError(EDecodeStatus Status, const std::string& Message)
{
	FDecodeResult Result;
	Result.Status = Status;
	Result.ErrorMessage = Message;
	return Result;
}

bool DecodeDriveCommandPayload(const uint8_t* Data, std::size_t Size, FDriveCommand& Out, std::string& OutError)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			OutError = "drive_command: truncated tag";
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("drive_command.drive_direction", "invalid wire type");
				return false;
			}
			Out.DriveDirection = static_cast<EDriveDirection>(Raw);
			if (!IsKnownDriveDirection(Out.DriveDirection))
			{
				OutError = FieldError("drive_command.drive_direction", "is unknown");
				return false;
			}
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("drive_command.steering_direction", "invalid wire type");
				return false;
			}
			Out.SteeringDirection = static_cast<ESteeringDirection>(Raw);
			if (!IsKnownSteeringDirection(Out.SteeringDirection))
			{
				OutError = FieldError("drive_command.steering_direction", "is unknown");
				return false;
			}
			break;
		case 3:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Throttle))
			{
				OutError = FieldError("drive_command.throttle", "invalid wire type");
				return false;
			}
			break;
		case 4:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Brake))
			{
				OutError = FieldError("drive_command.brake", "invalid wire type");
				return false;
			}
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				OutError = "drive_command: unknown field cannot be skipped";
				return false;
			}
			break;
		}
	}
	return true;
}

bool DecodeSetGearPayload(const uint8_t* Data, std::size_t Size, FSetGear& Out, std::string& OutError)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			OutError = "set_gear: truncated tag";
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.RequestId))
			{
				OutError = FieldError("set_gear.request_id", "invalid wire type");
				return false;
			}
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("set_gear.gear", "invalid wire type");
				return false;
			}
			Out.Gear = static_cast<EGear>(Raw);
			if (!IsKnownGear(Out.Gear))
			{
				OutError = FieldError("set_gear.gear", "is unknown");
				return false;
			}
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				OutError = "set_gear: unknown field cannot be skipped";
				return false;
			}
			break;
		}
	}
	return true;
}

bool DecodeDogActionPayload(const uint8_t* Data, std::size_t Size, FDogAction& Out, std::string& OutError)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			OutError = "dog_action: truncated tag";
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.RequestId))
			{
				OutError = FieldError("dog_action.request_id", "invalid wire type");
				return false;
			}
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("dog_action.action", "invalid wire type");
				return false;
			}
			Out.Action = static_cast<EDogActionType>(Raw);
			if (!IsKnownDogActionType(Out.Action))
			{
				OutError = FieldError("dog_action.action", "is unknown");
				return false;
			}
			break;
		case 3:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Speed))
			{
				OutError = FieldError("dog_action.speed", "invalid wire type");
				return false;
			}
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				OutError = "dog_action: unknown field cannot be skipped";
				return false;
			}
			break;
		}
	}
	return true;
}

bool DecodeEventAckPayload(const uint8_t* Data, std::size_t Size, FEventAck& Out, std::string& OutError)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			OutError = "event_ack: truncated tag";
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.RequestId))
			{
				OutError = FieldError("event_ack.request_id", "invalid wire type");
				return false;
			}
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("event_ack.accepted", "invalid wire type");
				return false;
			}
			Out.bAccepted = Raw != 0;
			break;
		case 3:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("event_ack.error_code", "invalid wire type");
				return false;
			}
			Out.ErrorCode = static_cast<EErrorCode>(Raw);
			if (!IsKnownErrorCode(Out.ErrorCode))
			{
				OutError = FieldError("event_ack.error_code", "is unknown");
				return false;
			}
			break;
		case 4:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("event_ack.active_gear", "invalid wire type");
				return false;
			}
			Out.ActiveGear = static_cast<EGear>(Raw);
			if (!IsKnownGear(Out.ActiveGear))
			{
				OutError = FieldError("event_ack.active_gear", "is unknown");
				return false;
			}
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				OutError = "event_ack: unknown field cannot be skipped";
				return false;
			}
			break;
		}
	}
	return true;
}

bool DecodeVehicleStatePayload(const uint8_t* Data, std::size_t Size, FVehicleState& Out, std::string& OutError)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			OutError = "vehicle_state: truncated tag";
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("vehicle_state.active_gear", "invalid wire type");
				return false;
			}
			Out.ActiveGear = static_cast<EGear>(Raw);
			if (!IsKnownGear(Out.ActiveGear))
			{
				OutError = FieldError("vehicle_state.active_gear", "is unknown");
				return false;
			}
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.LastReceivedDriveSeq))
			{
				OutError = FieldError("vehicle_state.last_received_drive_seq", "invalid wire type");
				return false;
			}
			break;
		case 3:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				OutError = FieldError("vehicle_state.watchdog_stopped", "invalid wire type");
				return false;
			}
			Out.bWatchdogStopped = Raw != 0;
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				OutError = "vehicle_state: unknown field cannot be skipped";
				return false;
			}
			break;
		}
	}
	return true;
}

std::vector<uint8_t> EncodeEnvelope(EMessageType Type, uint64_t Seq, uint32_t PayloadField,
	const std::vector<uint8_t>& Payload)
{
	std::vector<uint8_t> Out;
	Out.reserve(Payload.size() + 32);
	WriteEnumField(Out, 1, kVehicleControlMagic);
	WriteEnumField(Out, 2, kVehicleControlProtocolMajor);
	WriteEnumField(Out, 3, kVehicleControlProtocolMinor);
	WriteEnumField(Out, 4, static_cast<uint32_t>(Type));
	WriteUInt64Field(Out, 5, Seq);
	WriteMessageField(Out, PayloadField, Payload);
	return Out;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// 校验
// ---------------------------------------------------------------------------
FValidationResult ValidateDriveCommand(const FDriveCommand& Command)
{
	if (!IsKnownDriveDirection(Command.DriveDirection))
	{
		return {false, FieldError("drive_command.drive_direction", "is unknown")};
	}
	if (!IsKnownSteeringDirection(Command.SteeringDirection))
	{
		return {false, FieldError("drive_command.steering_direction", "is unknown")};
	}
	if (!IsFinite(Command.Throttle) || Command.Throttle < 0.0f || Command.Throttle > 1.0f)
	{
		return {false, FieldError("drive_command.throttle", "must be finite and in range 0..1")};
	}
	if (!IsFinite(Command.Brake) || Command.Brake < 0.0f || Command.Brake > 1.0f)
	{
		return {false, FieldError("drive_command.brake", "must be finite and in range 0..1")};
	}
	return {true, std::string()};
}

FValidationResult ValidateSetGear(const FSetGear& SetGearValue)
{
	if (SetGearValue.RequestId == 0)
	{
		return {false, FieldError("set_gear.request_id", "must be non-zero")};
	}
	if (!IsKnownGear(SetGearValue.Gear))
	{
		return {false, FieldError("set_gear.gear", "is unknown")};
	}
	return {true, std::string()};
}

FValidationResult ValidateDogAction(const FDogAction& DogActionValue)
{
	if (DogActionValue.RequestId == 0)
	{
		return {false, FieldError("dog_action.request_id", "must be non-zero")};
	}
	if (!IsKnownDogActionType(DogActionValue.Action))
	{
		return {false, FieldError("dog_action.action", "is unknown")};
	}
	if (!IsFinite(DogActionValue.Speed) || DogActionValue.Speed < 0.0f || DogActionValue.Speed > 1.0f)
	{
		return {false, FieldError("dog_action.speed", "must be finite and in range 0..1")};
	}
	return {true, std::string()};
}

// ---------------------------------------------------------------------------
// 编码
// ---------------------------------------------------------------------------
FEncodeResult EncodeDriveCommand(uint64_t Seq, const FDriveCommand& Command)
{
	const FValidationResult Validation = ValidateDriveCommand(Command);
	if (!Validation)
	{
		return {{}, Validation.ErrorMessage};
	}
	std::vector<uint8_t> Payload;
	WriteEnumField(Payload, 1, static_cast<uint32_t>(Command.DriveDirection));
	WriteEnumField(Payload, 2, static_cast<uint32_t>(Command.SteeringDirection));
	WriteFloatField(Payload, 3, Command.Throttle);
	WriteFloatField(Payload, 4, Command.Brake);

	FEncodeResult Result;
	Result.Payload = EncodeEnvelope(EMessageType::DriveCommand, Seq, 10, Payload);
	return Result;
}

FEncodeResult EncodeSetGear(uint64_t Seq, const FSetGear& SetGearValue)
{
	const FValidationResult Validation = ValidateSetGear(SetGearValue);
	if (!Validation)
	{
		return {{}, Validation.ErrorMessage};
	}
	std::vector<uint8_t> Payload;
	WriteUInt64Field(Payload, 1, SetGearValue.RequestId);
	WriteEnumField(Payload, 2, static_cast<uint32_t>(SetGearValue.Gear));

	FEncodeResult Result;
	Result.Payload = EncodeEnvelope(EMessageType::SetGear, Seq, 11, Payload);
	return Result;
}

FEncodeResult EncodeDogAction(uint64_t Seq, const FDogAction& DogActionValue)
{
	const FValidationResult Validation = ValidateDogAction(DogActionValue);
	if (!Validation)
	{
		return {{}, Validation.ErrorMessage};
	}
	std::vector<uint8_t> Payload;
	WriteUInt64Field(Payload, 1, DogActionValue.RequestId);
	WriteEnumField(Payload, 2, static_cast<uint32_t>(DogActionValue.Action));
	WriteFloatField(Payload, 3, DogActionValue.Speed);

	FEncodeResult Result;
	Result.Payload = EncodeEnvelope(EMessageType::DogAction, Seq, 14, Payload);
	return Result;
}

FEncodeResult EncodeEventAck(uint64_t Seq, const FEventAck& EventAckValue)
{
	if (EventAckValue.RequestId == 0)
	{
		return {{}, FieldError("event_ack.request_id", "must be non-zero")};
	}
	if (!IsKnownErrorCode(EventAckValue.ErrorCode) || !IsKnownGear(EventAckValue.ActiveGear))
	{
		return {{}, FieldError("event_ack", "contains an unknown enum value")};
	}
	if ((EventAckValue.bAccepted && EventAckValue.ErrorCode != EErrorCode::None) ||
		(!EventAckValue.bAccepted && EventAckValue.ErrorCode == EErrorCode::None))
	{
		return {{}, FieldError("event_ack", "acceptance and error_code are inconsistent")};
	}
	std::vector<uint8_t> Payload;
	WriteUInt64Field(Payload, 1, EventAckValue.RequestId);
	WriteBoolField(Payload, 2, EventAckValue.bAccepted);
	WriteEnumField(Payload, 3, static_cast<uint32_t>(EventAckValue.ErrorCode));
	WriteEnumField(Payload, 4, static_cast<uint32_t>(EventAckValue.ActiveGear));

	FEncodeResult Result;
	Result.Payload = EncodeEnvelope(EMessageType::EventAck, Seq, 12, Payload);
	return Result;
}

FEncodeResult EncodeVehicleState(uint64_t Seq, const FVehicleState& State)
{
	if (!IsKnownGear(State.ActiveGear))
	{
		return {{}, FieldError("vehicle_state.active_gear", "is unknown")};
	}
	std::vector<uint8_t> Payload;
	WriteEnumField(Payload, 1, static_cast<uint32_t>(State.ActiveGear));
	WriteUInt64Field(Payload, 2, State.LastReceivedDriveSeq);
	WriteBoolField(Payload, 3, State.bWatchdogStopped);

	FEncodeResult Result;
	Result.Payload = EncodeEnvelope(EMessageType::VehicleState, Seq, 13, Payload);
	return Result;
}

// ---------------------------------------------------------------------------
// 解码
// ---------------------------------------------------------------------------
FDecodeResult DecodeEnvelope(const uint8_t* Data, std::size_t Size)
{
	if (Data == nullptr || Size == 0)
	{
		return DecodeError(EDecodeStatus::EmptyPayload, "empty payload");
	}

	FReader Reader(Data, Size);
	bool bHasMagic = false;
	bool bHasType = false;
	bool bHasPayload = false;
	uint32_t ProtocolMajor = 0;
	FVehicleEnvelope Envelope;

	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			return DecodeError(EDecodeStatus::DecodeFailed, "truncated envelope tag");
		}

		uint64_t Raw = 0;
		const uint8_t* PayloadData = nullptr;
		std::size_t PayloadSize = 0;
		std::string PayloadError;

		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "invalid magic field");
			}
			if (static_cast<uint32_t>(Raw) != kVehicleControlMagic)
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "missing or invalid magic");
			}
			bHasMagic = true;
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "invalid protocol_major field");
			}
			ProtocolMajor = static_cast<uint32_t>(Raw);
			break;
		case 3:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "invalid protocol_minor field");
			}
			break;
		case 4:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw))
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "invalid type field");
			}
			Envelope.Type = static_cast<EMessageType>(Raw);
			bHasType = true;
			break;
		case 5:
			if (WireType != kWireVarint || !Reader.ReadVarint(Envelope.Seq))
			{
				return DecodeError(EDecodeStatus::InvalidEnvelope, "invalid seq field");
			}
			break;
		case 10:
			if (WireType != kWireLengthDelimited || !Reader.ReadLengthDelimited(PayloadData, PayloadSize))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "invalid drive_command payload");
			}
			if (!DecodeDriveCommandPayload(PayloadData, PayloadSize, Envelope.DriveCommand, PayloadError))
			{
				return DecodeError(EDecodeStatus::InvalidField, PayloadError);
			}
			bHasPayload = true;
			break;
		case 11:
			if (WireType != kWireLengthDelimited || !Reader.ReadLengthDelimited(PayloadData, PayloadSize))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "invalid set_gear payload");
			}
			if (!DecodeSetGearPayload(PayloadData, PayloadSize, Envelope.SetGear, PayloadError))
			{
				return DecodeError(EDecodeStatus::InvalidField, PayloadError);
			}
			bHasPayload = true;
			break;
		case 12:
			if (WireType != kWireLengthDelimited || !Reader.ReadLengthDelimited(PayloadData, PayloadSize))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "invalid event_ack payload");
			}
			if (!DecodeEventAckPayload(PayloadData, PayloadSize, Envelope.EventAck, PayloadError))
			{
				return DecodeError(EDecodeStatus::InvalidField, PayloadError);
			}
			bHasPayload = true;
			break;
		case 13:
			if (WireType != kWireLengthDelimited || !Reader.ReadLengthDelimited(PayloadData, PayloadSize))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "invalid vehicle_state payload");
			}
			if (!DecodeVehicleStatePayload(PayloadData, PayloadSize, Envelope.VehicleState, PayloadError))
			{
				return DecodeError(EDecodeStatus::InvalidField, PayloadError);
			}
			bHasPayload = true;
			break;
		case 14:
			if (WireType != kWireLengthDelimited || !Reader.ReadLengthDelimited(PayloadData, PayloadSize))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "invalid dog_action payload");
			}
			if (!DecodeDogActionPayload(PayloadData, PayloadSize, Envelope.DogAction, PayloadError))
			{
				return DecodeError(EDecodeStatus::InvalidField, PayloadError);
			}
			bHasPayload = true;
			break;
		default:
			if (!Reader.SkipField(WireType))
			{
				return DecodeError(EDecodeStatus::DecodeFailed, "unknown envelope field cannot be skipped");
			}
			break;
		}
	}

	if (!bHasMagic)
	{
		return DecodeError(EDecodeStatus::InvalidEnvelope, "missing or invalid magic");
	}
	if (ProtocolMajor != 0 && ProtocolMajor != kVehicleControlProtocolMajor)
	{
		return DecodeError(EDecodeStatus::UnsupportedProtocol, "unsupported protocol_major");
	}
	if (!bHasType || !IsKnownMessageType(Envelope.Type))
	{
		return DecodeError(EDecodeStatus::InvalidEnvelope, "missing or unknown message type");
	}
	if (!bHasPayload)
	{
		return DecodeError(EDecodeStatus::UnexpectedPayload, "envelope carries no payload");
	}

	FDecodeResult Result;
	Result.Status = EDecodeStatus::Ok;
	Result.Envelope = Envelope;
	return Result;
}

FDecodeResult DecodeEnvelope(const std::vector<uint8_t>& Payload)
{
	return DecodeEnvelope(Payload.data(), Payload.size());
}

// ---------------------------------------------------------------------------
// 文本
// ---------------------------------------------------------------------------
const char* MessageTypeName(EMessageType Type)
{
	switch (Type)
	{
	case EMessageType::DriveCommand: return "drive_command";
	case EMessageType::SetGear: return "set_gear";
	case EMessageType::EventAck: return "event_ack";
	case EMessageType::VehicleState: return "vehicle_state";
	case EMessageType::DogAction: return "dog_action";
	case EMessageType::Unknown: default: return "unknown";
	}
}

const char* GearName(EGear Gear)
{
	switch (Gear)
	{
	case EGear::Neutral: return "neutral";
	case EGear::Forward: return "forward";
	case EGear::Reverse: return "reverse";
	default: return "unknown";
	}
}

const char* DriveDirectionName(EDriveDirection Direction)
{
	switch (Direction)
	{
	case EDriveDirection::Stop: return "stop";
	case EDriveDirection::Forward: return "forward";
	case EDriveDirection::Reverse: return "reverse";
	default: return "unknown";
	}
}

const char* SteeringDirectionName(ESteeringDirection Direction)
{
	switch (Direction)
	{
	case ESteeringDirection::Center: return "center";
	case ESteeringDirection::Left: return "left";
	case ESteeringDirection::Right: return "right";
	default: return "unknown";
	}
}

const char* DogActionName(EDogActionType Action)
{
	switch (Action)
	{
	case EDogActionType::LateralLeft: return "lateral_left";
	case EDogActionType::LateralRight: return "lateral_right";
	case EDogActionType::LateralStop: return "lateral_stop";
	case EDogActionType::Stand: return "stand";
	case EDogActionType::LieDown: return "lie_down";
	case EDogActionType::Unknown: default: return "unknown";
	}
}

const char* ErrorCodeName(EErrorCode Code)
{
	switch (Code)
	{
	case EErrorCode::None: return "none";
	case EErrorCode::InvalidArgument: return "invalid_argument";
	case EErrorCode::InvalidState: return "invalid_state";
	case EErrorCode::Internal: return "internal";
	default: return "unknown";
	}
}

// ---------------------------------------------------------------------------
// FDriveCommandGate
// ---------------------------------------------------------------------------
FDriveCommandGate::FDriveCommandGate(uint32_t WatchdogMsIn)
	: WatchdogMs(WatchdogMsIn == 0 ? kDefaultDriveWatchdogMs : WatchdogMsIn)
{
}

void FDriveCommandGate::Start(uint64_t NowMs)
{
	StartedFlag = true;
	WatchdogStoppedFlag = false;
	bHasReceivedDrive = false;
	LastReceivedSeqValue = 0;
	LastValidCommandMs = NowMs;
}

void FDriveCommandGate::Stop()
{
	StartedFlag = false;
	WatchdogStoppedFlag = true;
}

FDriveReceiveResult FDriveCommandGate::Accept(uint64_t Seq, const FDriveCommand& Command, uint64_t NowMs)
{
	if (!StartedFlag)
	{
		return {EDriveReceiveStatus::NotStarted, true, "drive gate is not started"};
	}
	if (PollWatchdog(NowMs))
	{
		return {EDriveReceiveStatus::WatchdogExpired, true, "drive watchdog expired"};
	}
	if (bHasReceivedDrive && Seq <= LastReceivedSeqValue)
	{
		return {EDriveReceiveStatus::DuplicateOrOutOfOrder, false, "drive sequence is duplicate or out of order"};
	}
	const FValidationResult Validation = ValidateDriveCommand(Command);
	if (!Validation)
	{
		Stop();
		return {EDriveReceiveStatus::InvalidCommand, true, Validation.ErrorMessage};
	}
	bHasReceivedDrive = true;
	LastReceivedSeqValue = Seq;
	LastValidCommandMs = NowMs;
	return {EDriveReceiveStatus::Accepted, false, std::string()};
}

FDriveReceiveResult FDriveCommandGate::Recover(uint64_t Seq, const FDriveCommand& Command, uint64_t NowMs)
{
	if (StartedFlag || !WatchdogStoppedFlag)
	{
		return {EDriveReceiveStatus::NotStarted, true, "drive gate is not waiting for watchdog recovery"};
	}
	if (bHasReceivedDrive && Seq <= LastReceivedSeqValue)
	{
		return {EDriveReceiveStatus::DuplicateOrOutOfOrder, false, "drive sequence is duplicate or out of order"};
	}
	const FValidationResult Validation = ValidateDriveCommand(Command);
	if (!Validation)
	{
		return {EDriveReceiveStatus::InvalidCommand, true, Validation.ErrorMessage};
	}
	StartedFlag = true;
	WatchdogStoppedFlag = false;
	bHasReceivedDrive = true;
	LastReceivedSeqValue = Seq;
	LastValidCommandMs = NowMs;
	return {EDriveReceiveStatus::Accepted, false, std::string()};
}

bool FDriveCommandGate::PollWatchdog(uint64_t NowMs)
{
	if (!StartedFlag)
	{
		return WatchdogStoppedFlag;
	}
	if (NowMs >= LastValidCommandMs && NowMs - LastValidCommandMs >= WatchdogMs)
	{
		Stop();
		return true;
	}
	return false;
}

} // namespace console
} // namespace dozer
