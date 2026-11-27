// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console/src/app/fused_detection_view.h
#include "Core/FusedDetection.h"

#include <cstring>

namespace dozer
{
namespace console
{
namespace
{

constexpr uint32_t kWireVarint = 0;
constexpr uint32_t kWireFixed64 = 1;
constexpr uint32_t kWireLengthDelimited = 2;
constexpr uint32_t kWireFixed32 = 5;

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
		if (!ReadVarint(Length) || Length > Remaining())
		{
			return false;
		}
		OutData = Data + Pos;
		OutSize = static_cast<std::size_t>(Length);
		Pos += static_cast<std::size_t>(Length);
		return true;
	}

	bool ReadString(std::string& Out)
	{
		const uint8_t* Text = nullptr;
		std::size_t TextSize = 0;
		if (!ReadLengthDelimited(Text, TextSize))
		{
			return false;
		}
		Out.assign(reinterpret_cast<const char*>(Text), TextSize);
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
		return OutField != 0;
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
			if (Remaining() < 8)
			{
				return false;
			}
			Pos += 8;
			return true;
		case kWireLengthDelimited:
		{
			const uint8_t* Ignored = nullptr;
			std::size_t IgnoredSize = 0;
			return ReadLengthDelimited(Ignored, IgnoredSize);
		}
		case kWireFixed32:
			if (Remaining() < 4)
			{
				return false;
			}
			Pos += 4;
			return true;
		default:
			return false;
		}
	}

private:
	const uint8_t* Data = nullptr;
	std::size_t Size = 0;
	std::size_t Pos = 0;
};

bool DecodeTarget(const uint8_t* Data, std::size_t Size, FFusedTarget& Out)
{
	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.ClassId = static_cast<uint32_t>(Raw);
			break;
		case 2:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Score)) return false;
			break;
		case 3:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.X)) return false;
			break;
		case 4:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Y)) return false;
			break;
		case 5:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Width)) return false;
			break;
		case 6:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.Height)) return false;
			break;
		case 7:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.bHasTrackId = Raw != 0;
			break;
		case 8:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.TrackId = static_cast<uint32_t>(Raw);
			break;
		case 9:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.bHas3D = Raw != 0;
			break;
		case 10:
			if (WireType != kWireLengthDelimited || !Reader.ReadString(Out.CameraSourceId)) return false;
			break;
		case 11:
			if (WireType != kWireLengthDelimited || !Reader.ReadString(Out.RadarSourceId)) return false;
			break;
		case 12:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.RadarSensorId = static_cast<uint32_t>(Raw);
			break;
		case 13:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.RadarObjectId = static_cast<uint32_t>(Raw);
			break;
		case 14:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.PositionX)) return false;
			break;
		case 15:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.PositionY)) return false;
			break;
		case 16:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.PositionZ)) return false;
			break;
		case 17:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.VelocityX)) return false;
			break;
		case 18:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.VelocityY)) return false;
			break;
		case 19:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.VelocityZ)) return false;
			break;
		case 20:
			if (WireType != kWireFixed32 || !Reader.ReadFloat(Out.RadarRcs)) return false;
			break;
		default:
			if (!Reader.SkipField(WireType)) return false;
			break;
		}
	}
	return true;
}

} // anonymous namespace

bool DecodeFusedSnapshot(const uint8_t* Data, std::size_t Size, FFusedSnapshot& Out)
{
	if (Data == nullptr || Size == 0 || Size > kMaxFusedSnapshotBytes)
	{
		return false;
	}

	FReader Reader(Data, Size);
	while (!Reader.Eof())
	{
		uint32_t Field = 0;
		uint32_t WireType = 0;
		if (!Reader.ReadTag(Field, WireType))
		{
			return false;
		}
		uint64_t Raw = 0;
		switch (Field)
		{
		case 1:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.Sequence)) return false;
			break;
		case 2:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.CaptureTimeNs = static_cast<int64_t>(Raw);
			break;
		case 3:
			if (WireType != kWireLengthDelimited || !Reader.ReadString(Out.FrameId)) return false;
			break;
		case 4:
			if (WireType != kWireLengthDelimited || !Reader.ReadString(Out.SourceId)) return false;
			break;
		case 5:
			if (WireType != kWireVarint || !Reader.ReadVarint(Out.FrameSeq)) return false;
			break;
		case 6:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.ImageWidth = static_cast<uint32_t>(Raw);
			break;
		case 7:
			if (WireType != kWireVarint || !Reader.ReadVarint(Raw)) return false;
			Out.ImageHeight = static_cast<uint32_t>(Raw);
			break;
		case 8:
		{
			if (WireType != kWireLengthDelimited) return false;
			const uint8_t* TargetData = nullptr;
			std::size_t TargetSize = 0;
			if (!Reader.ReadLengthDelimited(TargetData, TargetSize)) return false;
			FFusedTarget Target;
			if (!DecodeTarget(TargetData, TargetSize, Target)) return false;
			Out.Targets.push_back(Target);
			break;
		}
		default:
			if (!Reader.SkipField(WireType)) return false;
			break;
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// 编码（模拟端使用）
// ---------------------------------------------------------------------------
namespace
{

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

void WriteVarintField(std::vector<uint8_t>& Out, uint32_t Field, uint64_t Value)
{
	if (Value == 0)
	{
		return;
	}
	WriteTag(Out, Field, kWireVarint);
	WriteVarint(Out, Value);
}

void WriteFloatField(std::vector<uint8_t>& Out, uint32_t Field, float Value)
{
	if (Value == 0.0f)
	{
		return;
	}
	WriteTag(Out, Field, kWireFixed32);
	uint32_t Bits = 0;
	std::memcpy(&Bits, &Value, sizeof(Bits));
	for (int32_t Index = 0; Index < 4; ++Index)
	{
		Out.push_back(static_cast<uint8_t>((Bits >> (8 * Index)) & 0xffu));
	}
}

void WriteStringField(std::vector<uint8_t>& Out, uint32_t Field, const std::string& Value)
{
	if (Value.empty())
	{
		return;
	}
	WriteTag(Out, Field, kWireLengthDelimited);
	WriteVarint(Out, static_cast<uint64_t>(Value.size()));
	Out.insert(Out.end(), Value.begin(), Value.end());
}

void WriteMessageField(std::vector<uint8_t>& Out, uint32_t Field, const std::vector<uint8_t>& Payload)
{
	if (Payload.empty())
	{
		return;
	}
	WriteTag(Out, Field, kWireLengthDelimited);
	WriteVarint(Out, static_cast<uint64_t>(Payload.size()));
	Out.insert(Out.end(), Payload.begin(), Payload.end());
}

std::vector<uint8_t> EncodeTarget(const FFusedTarget& Target)
{
	std::vector<uint8_t> Out;
	WriteVarintField(Out, 1, Target.ClassId);
	WriteFloatField(Out, 2, Target.Score);
	WriteFloatField(Out, 3, Target.X);
	WriteFloatField(Out, 4, Target.Y);
	WriteFloatField(Out, 5, Target.Width);
	WriteFloatField(Out, 6, Target.Height);
	WriteVarintField(Out, 7, Target.bHasTrackId ? 1u : 0u);
	WriteVarintField(Out, 8, Target.TrackId);
	WriteVarintField(Out, 9, Target.bHas3D ? 1u : 0u);
	WriteStringField(Out, 10, Target.CameraSourceId);
	WriteStringField(Out, 11, Target.RadarSourceId);
	WriteVarintField(Out, 12, Target.RadarSensorId);
	WriteVarintField(Out, 13, Target.RadarObjectId);
	WriteFloatField(Out, 14, Target.PositionX);
	WriteFloatField(Out, 15, Target.PositionY);
	WriteFloatField(Out, 16, Target.PositionZ);
	WriteFloatField(Out, 17, Target.VelocityX);
	WriteFloatField(Out, 18, Target.VelocityY);
	WriteFloatField(Out, 19, Target.VelocityZ);
	WriteFloatField(Out, 20, Target.RadarRcs);
	return Out;
}

} // anonymous namespace

std::vector<uint8_t> EncodeFusedSnapshot(const FFusedSnapshot& Snapshot)
{
	std::vector<uint8_t> Out;
	WriteVarintField(Out, 1, Snapshot.Sequence);
	WriteVarintField(Out, 2, static_cast<uint64_t>(Snapshot.CaptureTimeNs));
	WriteStringField(Out, 3, Snapshot.FrameId);
	WriteStringField(Out, 4, Snapshot.SourceId);
	WriteVarintField(Out, 5, Snapshot.FrameSeq);
	WriteVarintField(Out, 6, Snapshot.ImageWidth);
	WriteVarintField(Out, 7, Snapshot.ImageHeight);
	for (const FFusedTarget& Target : Snapshot.Targets)
	{
		WriteMessageField(Out, 8, EncodeTarget(Target));
	}
	return Out;
}

// ---------------------------------------------------------------------------
// FFusedDetectionView
// ---------------------------------------------------------------------------
namespace
{

bool IsKnownCameraName(const std::string& Camera)
{
	return Camera == "front_left" || Camera == "front_right" || Camera == "front" ||
		Camera == "rear" || Camera == "left" || Camera == "right";
}

} // anonymous namespace

FFusedDetectionView::FSnapshotPtr FFusedDetectionView::FTimedSnapshot::Get(FClock::time_point Now) const
{
	if (!Snapshot)
	{
		return nullptr;
	}
	if (Now - ReceivedAt <= std::chrono::milliseconds(kDetectionSnapshotTtlMs))
	{
		return Snapshot;
	}
	return nullptr;
}

bool FFusedDetectionView::Update(const uint8_t* Data, std::size_t Size, FClock::time_point ReceivedAt)
{
	if (Data == nullptr || Size == 0 || Size > kMaxFusedSnapshotBytes)
	{
		return false;
	}

	auto Next = std::make_shared<FFusedSnapshot>();
	if (!DecodeFusedSnapshot(Data, Size, *Next) || Next->Sequence == 0)
	{
		return false;
	}

	const std::string Prefix = kCameraUpdatePrefix;
	FTimedSnapshot* Entry = &Full;
	if (Next->SourceId.compare(0, Prefix.size(), Prefix) == 0)
	{
		const std::string Camera = Next->SourceId.substr(Prefix.size());
		if (!IsKnownCameraName(Camera))
		{
			return false;
		}
		Entry = &Cameras[Camera];
	}

	if (Entry->Snapshot && Next->Sequence <= Entry->Snapshot->Sequence)
	{
		return false;
	}
	Entry->Snapshot = Next;
	Entry->ReceivedAt = ReceivedAt;
	return true;
}

FFusedDetectionView::FSnapshotPtr FFusedDetectionView::GetFull(FClock::time_point Now) const
{
	return Full.Get(Now);
}

void FFusedDetectionView::GetOverlays(FClock::time_point Now, std::vector<FSnapshotPtr>& Out) const
{
	Out.clear();
	if (Cameras.empty())
	{
		if (auto Snapshot = Full.Get(Now))
		{
			Out.push_back(Snapshot);
		}
		return;
	}
	for (const auto& Camera : Cameras)
	{
		if (auto Snapshot = Camera.second.Get(Now))
		{
			Out.push_back(Snapshot);
		}
	}
}

void FFusedDetectionView::Clear()
{
	Full = FTimedSnapshot{};
	Cameras.clear();
}

} // namespace console
} // namespace dozer
