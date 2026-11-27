// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/protocols/vision/src/view_control_protocol.cpp
#include "Core/ViewProtocol.h"

namespace dozer
{
namespace console
{
namespace
{

constexpr std::size_t kPayloadSize = 20;

void WriteU16(std::vector<uint8_t>& Payload, uint16_t Value)
{
	Payload.push_back(static_cast<uint8_t>(Value & 0xffu));
	Payload.push_back(static_cast<uint8_t>((Value >> 8) & 0xffu));
}

void WriteU32(std::vector<uint8_t>& Payload, uint32_t Value)
{
	for (int32_t Shift = 0; Shift < 32; Shift += 8)
	{
		Payload.push_back(static_cast<uint8_t>((Value >> Shift) & 0xffu));
	}
}

void WriteU64(std::vector<uint8_t>& Payload, uint64_t Value)
{
	for (int32_t Shift = 0; Shift < 64; Shift += 8)
	{
		Payload.push_back(static_cast<uint8_t>((Value >> Shift) & 0xffu));
	}
}

uint16_t ReadU16(const uint8_t* Data)
{
	return static_cast<uint16_t>(Data[0]) |
		static_cast<uint16_t>(static_cast<uint16_t>(Data[1]) << 8);
}

uint32_t ReadU32(const uint8_t* Data)
{
	uint32_t Value = 0;
	for (int32_t Index = 0; Index < 4; ++Index)
	{
		Value |= static_cast<uint32_t>(Data[Index]) << (Index * 8);
	}
	return Value;
}

uint64_t ReadU64(const uint8_t* Data)
{
	uint64_t Value = 0;
	for (int32_t Index = 0; Index < 8; ++Index)
	{
		Value |= static_cast<uint64_t>(Data[Index]) << (Index * 8);
	}
	return Value;
}

FViewDecodeResult DecodeError(EDecodeStatus Status, const std::string& Message)
{
	FViewDecodeResult Result;
	Result.Status = Status;
	Result.ErrorMessage = Message;
	return Result;
}

} // anonymous namespace

bool IsKnownViewMode(EViewMode Mode)
{
	return Mode >= EViewMode::Binocular && Mode <= EViewMode::SurroundRight;
}

FViewEncodeResult EncodeViewControl(uint64_t Seq, EViewMode EnableView)
{
	if (!IsKnownViewMode(EnableView))
	{
		return {{}, "enable_view is unknown"};
	}

	FViewEncodeResult Result;
	Result.Payload.reserve(kPayloadSize);
	WriteU32(Result.Payload, kViewControlMagic);
	WriteU16(Result.Payload, kViewControlProtocolMajor);
	WriteU16(Result.Payload, kViewControlProtocolMinor);
	WriteU64(Result.Payload, Seq);
	WriteU32(Result.Payload, static_cast<uint32_t>(EnableView));
	return Result;
}

FViewDecodeResult DecodeViewControl(const uint8_t* Data, std::size_t Size)
{
	if (Data == nullptr || Size == 0)
	{
		return DecodeError(EDecodeStatus::EmptyPayload, "empty payload");
	}
	if (Size != kPayloadSize)
	{
		return DecodeError(EDecodeStatus::InvalidField, "invalid payload size");
	}
	if (ReadU32(Data) != kViewControlMagic)
	{
		return DecodeError(EDecodeStatus::InvalidEnvelope, "missing or invalid magic");
	}
	if (ReadU16(Data + 4) != kViewControlProtocolMajor)
	{
		return DecodeError(EDecodeStatus::UnsupportedProtocol, "unsupported protocol_major");
	}

	const EViewMode EnableView = static_cast<EViewMode>(ReadU32(Data + 16));
	if (!IsKnownViewMode(EnableView))
	{
		return DecodeError(EDecodeStatus::InvalidField, "enable_view is unknown");
	}

	FViewDecodeResult Result;
	Result.Status = EDecodeStatus::Ok;
	Result.Envelope.Seq = ReadU64(Data + 8);
	Result.Envelope.EnableView = EnableView;
	return Result;
}

const char* ViewModeName(EViewMode Mode)
{
	switch (Mode)
	{
	case EViewMode::Binocular: return "binocular";
	case EViewMode::Surround: return "surround";
	case EViewMode::SurroundFront: return "surround_front";
	case EViewMode::SurroundRear: return "surround_rear";
	case EViewMode::SurroundLeft: return "surround_left";
	case EViewMode::SurroundRight: return "surround_right";
	case EViewMode::Unknown: default: return "unknown";
	}
}

} // namespace console
} // namespace dozer
