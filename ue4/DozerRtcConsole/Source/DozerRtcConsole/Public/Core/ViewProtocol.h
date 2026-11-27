// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/protocols/vision/src/view_control_protocol.cpp
#pragma once

#include "Core/ConsoleTypes.h"

namespace dozer
{
namespace console
{

struct FViewControlEnvelope
{
	uint64_t Seq = 0;
	EViewMode EnableView = EViewMode::Unknown;
};

struct FViewEncodeResult
{
	std::vector<uint8_t> Payload;
	std::string ErrorMessage;
	explicit operator bool() const { return ErrorMessage.empty(); }
};

struct FViewDecodeResult
{
	EDecodeStatus Status = EDecodeStatus::InvalidEnvelope;
	FViewControlEnvelope Envelope;
	std::string ErrorMessage;
	explicit operator bool() const { return Status == EDecodeStatus::Ok; }
};

FViewEncodeResult EncodeViewControl(uint64_t Seq, EViewMode EnableView);
FViewDecodeResult DecodeViewControl(const uint8_t* Data, std::size_t Size);

bool IsKnownViewMode(EViewMode Mode);
const char* ViewModeName(EViewMode Mode);

} // namespace console
} // namespace dozer
