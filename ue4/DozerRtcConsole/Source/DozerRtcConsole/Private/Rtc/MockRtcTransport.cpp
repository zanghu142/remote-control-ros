// Copyright (c) 2026.
#include "Rtc/MockRtcTransport.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Core/FusedDetection.h"
#include "Core/ViewProtocol.h"

namespace dozer
{
namespace console
{
namespace
{

constexpr int32_t kStereoWidth = 480;
constexpr int32_t kStereoHeight = 270;
constexpr int32_t kTileWidth = 320;
constexpr int32_t kTileHeight = 180;
constexpr int32_t kGridWidth = 320;
constexpr int32_t kGridHeight = 180;
constexpr int32_t kFrameIntervalMs = 1000 / 6;
constexpr int32_t kStateIntervalMs = 50;
constexpr int32_t kFusedIntervalMs = 200;
constexpr int32_t kAudioIntervalMs = 20;
constexpr int32_t kMockAudioSampleRate = 48000;
constexpr int32_t kMockAudioChannels = 2;

void FillRect(uint8_t* Buffer, int32_t Width, int32_t Height,
	int32_t X0, int32_t Y0, int32_t X1, int32_t Y1,
	uint8_t B, uint8_t G, uint8_t R)
{
	const int32_t Left = std::max(0, X0);
	const int32_t Top = std::max(0, Y0);
	const int32_t Right = std::min(Width, X1);
	const int32_t Bottom = std::min(Height, Y1);
	for (int32_t Y = Top; Y < Bottom; ++Y)
	{
		uint8_t* Row = Buffer + static_cast<std::size_t>(Y) * Width * 4;
		for (int32_t X = Left; X < Right; ++X)
		{
			uint8_t* Pixel = Row + static_cast<std::size_t>(X) * 4;
			Pixel[0] = B;
			Pixel[1] = G;
			Pixel[2] = R;
			Pixel[3] = 255;
		}
	}
}

void DrawRectOutline(uint8_t* Buffer, int32_t Width, int32_t Height,
	int32_t X0, int32_t Y0, int32_t X1, int32_t Y1, int32_t Thickness,
	uint8_t B, uint8_t G, uint8_t R)
{
	FillRect(Buffer, Width, Height, X0, Y0, X1, Y0 + Thickness, B, G, R);
	FillRect(Buffer, Width, Height, X0, Y1 - Thickness, X1, Y1, B, G, R);
	FillRect(Buffer, Width, Height, X0, Y0, X0 + Thickness, Y1, B, G, R);
	FillRect(Buffer, Width, Height, X1 - Thickness, Y0, X1, Y1, B, G, R);
}

// 合成一帧"相机画面"：渐变天空 + 地面带 + 移动目标 + 竖向纹理。
void RenderCameraFrame(std::vector<uint8_t>& Out, int32_t Width, int32_t Height,
	float Phase, uint8_t TintB, uint8_t TintG, uint8_t TintR)
{
	Out.resize(static_cast<std::size_t>(Width) * Height * 4);
	for (int32_t Y = 0; Y < Height; ++Y)
	{
		uint8_t* Row = Out.data() + static_cast<std::size_t>(Y) * Width * 4;
		const float Vertical = static_cast<float>(Y) / static_cast<float>(std::max(1, Height - 1));
		const uint8_t B = static_cast<uint8_t>(22 + Vertical * 18.0f);
		const uint8_t G = static_cast<uint8_t>(26 + Vertical * 12.0f);
		const uint8_t R = static_cast<uint8_t>(30 + Vertical * 6.0f);
		for (int32_t X = 0; X < Width; ++X)
		{
			uint8_t* Pixel = Row + static_cast<std::size_t>(X) * 4;
			const bool bStripe = ((X / 24) % 2) == 0;
			Pixel[0] = static_cast<uint8_t>(B + (bStripe ? 3 : 0));
			Pixel[1] = static_cast<uint8_t>(G + (bStripe ? 2 : 0));
			Pixel[2] = R;
			Pixel[3] = 255;
		}
	}

	// 地面
	const int32_t GroundY = static_cast<int32_t>(Height * 0.62f);
	FillRect(Out.data(), Width, Height, 0, GroundY, Width, Height, 34, 38, 36);
	// 车道线
	const int32_t LaneHeight = std::max(2, Height / 60);
	for (int32_t X = 0; X < Width; X += 48)
	{
		FillRect(Out.data(), Width, Height, X, GroundY + (Height - GroundY) / 2, X + 22,
			GroundY + (Height - GroundY) / 2 + LaneHeight, 96, 104, 96);
	}

	// 移动目标：横向漂移的箱体 + 描边
	const int32_t BoxWidth = std::max(16, Width / 7);
	const int32_t BoxHeight = std::max(12, Height / 5);
	const float Travel = std::fmod(std::fmod(Phase, 1.0f) + 1.0f, 1.0f);
	const int32_t BoxX = static_cast<int32_t>((Width + BoxWidth) * Travel) - BoxWidth;
	const int32_t BoxY = GroundY - BoxHeight;
	FillRect(Out.data(), Width, Height, BoxX, BoxY, BoxX + BoxWidth, BoxY + BoxHeight,
		TintB, TintG, TintR);
	DrawRectOutline(Out.data(), Width, Height, BoxX, BoxY, BoxX + BoxWidth, BoxY + BoxHeight, 2,
		230, 238, 244);
}

std::string UpperName(const char* Name)
{
	return std::string(Name);
}

} // anonymous namespace

void FMockRtcTransport::Start(const FRtcConfig& InConfig)
{
	Config = InConfig;
	bStarted = true;
	bLoggedIn = false;
	bRoomOpen = false;
	ElapsedMs = 0;
	LoginAtMs = 500;
	Devices.clear();

	std::vector<std::string> Ids = Config.MockDeviceIds;
	if (Ids.empty())
	{
		Ids = {"car_1", "car_2", "car_3", "car_4"};
	}
	for (std::size_t Index = 0; Index < Ids.size(); ++Index)
	{
		FDevice Device;
		Device.DeviceId = Ids[Index];
		Device.SessionId = 1001 + static_cast<uint32_t>(Index);
		Device.Phase = static_cast<float>(Index) * 0.21f;
		Device.TintB = static_cast<uint8_t>(70 + Index * 30);
		Device.TintG = static_cast<uint8_t>(150 - Index * 12);
		Device.TintR = static_cast<uint8_t>(90 + Index * 24);
		Devices.push_back(Device);
	}
	EmitServerState(ERtcServerState::Connecting);
}

void FMockRtcTransport::Shutdown()
{
	DisconnectDevices();
	bStarted = false;
	bLoggedIn = false;
	EmitServerState(ERtcServerState::Disconnected);
}

void FMockRtcTransport::Tick(float DeltaSeconds)
{
	if (!bStarted)
	{
		return;
	}
	const uint64_t DeltaMs = static_cast<uint64_t>(std::max(0.0f, DeltaSeconds) * 1000.0f);
	ElapsedMs += DeltaMs == 0 ? 1 : DeltaMs;

	if (!bLoggedIn && ElapsedMs >= LoginAtMs)
	{
		bLoggedIn = true;
		EmitServerState(ERtcServerState::Logined);
		EmitRoomList({"test1", "demo", "zhejianglab"});
	}
	if (!bLoggedIn)
	{
		return;
	}
	if (bRoomOpen)
	{
		ConnectDevices(ElapsedMs);
	}
	for (FDevice& Device : Devices)
	{
		if (Device.bOnline)
		{
			TickDevice(Device, ElapsedMs, DeltaSeconds);
		}
	}
}

void FMockRtcTransport::OpenRoom(const std::string& InRoomId)
{
	if (!bLoggedIn)
	{
		return;
	}
	RoomId = InRoomId;
	bRoomOpen = true;
	EmitRoomEvent("open", RoomId);
	for (std::size_t Index = 0; Index < Devices.size(); ++Index)
	{
		Devices[Index].JoinAtMs = ElapsedMs + 600 + static_cast<uint64_t>(Index) * 260;
	}
}

void FMockRtcTransport::CloseRoom(const std::string& InRoomId)
{
	if (!bRoomOpen)
	{
		return;
	}
	EmitRoomEvent("close", InRoomId.empty() ? RoomId : InRoomId);
	DisconnectDevices();
	bRoomOpen = false;
}

void FMockRtcTransport::QueryRooms()
{
	if (!bLoggedIn)
	{
		return;
	}
	EmitRoomList({RoomId.empty() ? "test1" : RoomId, "demo", "zhejianglab"});
}

void FMockRtcTransport::JoinRoom(const std::string& InRoomId)
{
	if (!bLoggedIn)
	{
		return;
	}
	RoomId = InRoomId;
	bRoomOpen = true;
	EmitRoomEvent("join", RoomId);
	for (std::size_t Index = 0; Index < Devices.size(); ++Index)
	{
		Devices[Index].JoinAtMs = ElapsedMs + 400 + static_cast<uint64_t>(Index) * 200;
	}
}

void FMockRtcTransport::LeaveRoom()
{
	EmitRoomEvent("leave", RoomId);
	DisconnectDevices();
	bRoomOpen = false;
}

void FMockRtcTransport::SetVideoSource(const std::string& SourceId)
{
	ViewSource = SourceId;
}

bool FMockRtcTransport::SendData(uint32_t SessionId, const std::string& Label,
	const uint8_t* Data, std::size_t Size)
{
	if (Data == nullptr || Size == 0)
	{
		return false;
	}
	FDevice* Target = nullptr;
	for (FDevice& Device : Devices)
	{
		if (Device.bOnline && Device.SessionId == SessionId)
		{
			Target = &Device;
			break;
		}
	}
	if (Target == nullptr)
	{
		return false;
	}

	if (Label == kVehicleControlChannel)
	{
		const FDecodeResult Decoded = DecodeEnvelope(Data, Size);
		if (!Decoded || Decoded.Envelope.Type != EMessageType::DriveCommand)
		{
			return false;
		}
		HandleDriveCommand(*Target, Decoded.Envelope, ElapsedMs);
		return true;
	}
	if (Label == kVehicleEventChannel)
	{
		const FDecodeResult Decoded = DecodeEnvelope(Data, Size);
		if (!Decoded)
		{
			return false;
		}
		if (Decoded.Envelope.Type == EMessageType::SetGear)
		{
			HandleSetGear(*Target, Decoded.Envelope, ElapsedMs);
			return true;
		}
		if (Decoded.Envelope.Type == EMessageType::DogAction)
		{
			HandleDogAction(*Target, Decoded.Envelope, ElapsedMs);
			return true;
		}
		return false;
	}
	if (Label == kViewControlChannel)
	{
		const FViewDecodeResult Decoded = DecodeViewControl(Data, Size);
		return static_cast<bool>(Decoded);
	}
	return false;
}

void FMockRtcTransport::ConnectDevices(uint64_t NowMs)
{
	for (FDevice& Device : Devices)
	{
		if (Device.bOnline || NowMs < Device.JoinAtMs)
		{
			continue;
		}
		Device.bOnline = true;
		Device.NextFrameMs = NowMs;
		Device.NextStateMs = NowMs;
		Device.NextFusedMs = NowMs;
		Device.NextAudioMs = NowMs;
		Device.LastStatsMs = NowMs;

		EmitP2PState(Device.SessionId, ERtcP2PState::Connected);
		EmitChannelState(Device.SessionId, kDeviceIdentityChannel, ERtcChannelState::Open);
		EmitChannelState(Device.SessionId, kVehicleControlChannel, ERtcChannelState::Open);
		EmitChannelState(Device.SessionId, kVehicleEventChannel, ERtcChannelState::Open);
		EmitChannelState(Device.SessionId, kVehicleStateChannel, ERtcChannelState::Open);
		EmitChannelState(Device.SessionId, kFusedDetectionChannel, ERtcChannelState::Open);
		EmitMessage(Device.SessionId, kDeviceIdentityChannel,
			reinterpret_cast<const uint8_t*>(Device.DeviceId.data()), Device.DeviceId.size());
	}
}

void FMockRtcTransport::DisconnectDevices()
{
	for (FDevice& Device : Devices)
	{
		if (!Device.bOnline)
		{
			continue;
		}
		Device.bOnline = false;
		Device.Gate.Stop();
		EmitP2PState(Device.SessionId, ERtcP2PState::Disconnected);
		EmitChannelState(Device.SessionId, kVehicleControlChannel, ERtcChannelState::Closed);
		EmitChannelState(Device.SessionId, kVehicleStateChannel, ERtcChannelState::Closed);
		EmitChannelState(Device.SessionId, kFusedDetectionChannel, ERtcChannelState::Closed);
		EmitChannelState(Device.SessionId, kDeviceIdentityChannel, ERtcChannelState::Closed);
	}
}

void FMockRtcTransport::TickDevice(FDevice& Device, uint64_t NowMs, float DeltaSeconds)
{
	Device.Phase += DeltaSeconds * 0.05f;

	const bool bWatchdogStopped = Device.Gate.PollWatchdog(NowMs);
	if (bWatchdogStopped)
	{
		Device.Throttle = 0.0f;
	}

	if (NowMs >= Device.NextFrameMs)
	{
		Device.NextFrameMs = NowMs + kFrameIntervalMs;
		EmitFrames(Device, NowMs);
	}
	if (NowMs >= Device.NextStateMs)
	{
		Device.NextStateMs = NowMs + kStateIntervalMs;
		EmitDeviceState(Device, NowMs);
	}
	if (NowMs >= Device.NextFusedMs)
	{
		Device.NextFusedMs = NowMs + kFusedIntervalMs;
		EmitFusedDetections(Device, NowMs);
	}
	if (NowMs >= Device.NextAudioMs)
	{
		Device.NextAudioMs = NowMs + kAudioIntervalMs;
		EmitAudioFrames(Device, NowMs);
	}
	if (NowMs - Device.LastStatsMs >= 1000)
	{
		Device.LastStatsMs = NowMs;
		EmitNetStats(Device, NowMs);
	}
}

void FMockRtcTransport::EmitFrames(FDevice& Device, uint64_t NowMs)
{
	const float Phase = Device.Phase;
	struct FStreamSpec
	{
		const char* SourceId;
		int32_t Width;
		int32_t Height;
		float PhaseOffset;
		uint8_t TintB;
		uint8_t TintG;
		uint8_t TintR;
	};
	// 只有 stereo / surround_grid 用较大的尺寸，四路单画面用 320x180。
	const FStreamSpec Specs[] = {
		{"stereo", kStereoWidth, kStereoHeight, 0.0f, Device.TintB, Device.TintG, Device.TintR},
		{"surround_grid", kGridWidth, kGridHeight, 0.05f, Device.TintB, Device.TintG, Device.TintR},
		{"surround_front", kTileWidth, kTileHeight, 0.10f, Device.TintB, Device.TintG, Device.TintR},
		{"surround_rear", kTileWidth, kTileHeight, 0.35f, Device.TintB, Device.TintG, Device.TintR},
		{"surround_left", kTileWidth, kTileHeight, 0.60f, Device.TintB, Device.TintG, Device.TintR},
		{"surround_right", kTileWidth, kTileHeight, 0.85f, Device.TintB, Device.TintG, Device.TintR},
	};

	for (const FStreamSpec& Spec : Specs)
	{
		FRtcVideoFrame Frame;
		Frame.SessionId = Device.SessionId;
		Frame.SourceId = UpperName(Spec.SourceId);
		Frame.Width = Spec.Width;
		Frame.Height = Spec.Height;
		Frame.Dimension = 4;
		Frame.FrameSeq = ++Device.FramesSent;

		if (Frame.SourceId == "stereo")
		{
			// 双目：左右各占一半，拼接成一张 SBS 图
			const int32_t EyeWidth = Spec.Width / 2;
			std::vector<uint8_t> LeftEye;
			std::vector<uint8_t> RightEye;
			RenderCameraFrame(LeftEye, EyeWidth, Spec.Height, Phase + Spec.PhaseOffset,
				Spec.TintB, Spec.TintG, Spec.TintR);
			RenderCameraFrame(RightEye, EyeWidth, Spec.Height, Phase + Spec.PhaseOffset + 0.03f,
				Spec.TintB, Spec.TintG, Spec.TintR);
			Frame.Buffer.resize(static_cast<std::size_t>(Spec.Width) * Spec.Height * 4);
			for (int32_t Y = 0; Y < Spec.Height; ++Y)
			{
				std::memcpy(Frame.Buffer.data() + static_cast<std::size_t>(Y) * Spec.Width * 4,
					LeftEye.data() + static_cast<std::size_t>(Y) * EyeWidth * 4, EyeWidth * 4);
				std::memcpy(Frame.Buffer.data() + static_cast<std::size_t>(Y) * Spec.Width * 4 + EyeWidth * 4,
					RightEye.data() + static_cast<std::size_t>(Y) * EyeWidth * 4, EyeWidth * 4);
			}
			// 中缝
			for (int32_t Y = 0; Y < Spec.Height; ++Y)
			{
				uint8_t* Pixel = Frame.Buffer.data() +
					static_cast<std::size_t>(Y) * Spec.Width * 4 + EyeWidth * 4 - 2;
				Pixel[0] = 40;
				Pixel[1] = 44;
				Pixel[2] = 48;
			}
		}
		else
		{
			RenderCameraFrame(Frame.Buffer, Spec.Width, Spec.Height, Phase + Spec.PhaseOffset,
				Spec.TintB, Spec.TintG, Spec.TintR);
		}

		EmitFrame(Frame);
	}
	(void)NowMs;
}

void FMockRtcTransport::EmitDeviceState(FDevice& Device, uint64_t NowMs)
{
	FVehicleState State;
	State.ActiveGear = Device.Gear;
	State.LastReceivedDriveSeq = Device.LastDriveSeq;
	State.bWatchdogStopped = Device.Gate.bWatchdogStopped();
	const FEncodeResult Encoded = EncodeVehicleState(++Device.StateSeq, State);
	if (Encoded)
	{
		EmitMessage(Device.SessionId, kVehicleStateChannel, Encoded.Payload.data(), Encoded.Payload.size());
	}
	(void)NowMs;
}

void FMockRtcTransport::EmitFusedDetections(FDevice& Device, uint64_t NowMs)
{
	struct FCameraSpec
	{
		const char* Camera;
		float Offset;
	};
	const FCameraSpec Cameras[] = {
		{"front_left", 0.0f},
		{"front_right", 0.03f},
		{"front", 0.10f},
		{"rear", 0.35f},
		{"left", 0.60f},
		{"right", 0.85f},
	};

	for (const FCameraSpec& Camera : Cameras)
	{
		FFusedSnapshot Snapshot;
		Snapshot.Sequence = ++Device.FusedSeq;
		Snapshot.CaptureTimeNs = static_cast<int64_t>(NowMs) * 1000000;
		Snapshot.FrameId = std::string("fused:") + Camera.Camera;
		Snapshot.SourceId = std::string(kCameraUpdatePrefix) + Camera.Camera;
		Snapshot.FrameSeq = Device.FramesSent;
		Snapshot.ImageWidth = 1280;
		Snapshot.ImageHeight = 720;

		// 一个横向漂移的目标 + 一个静止目标；双目时把框限制在各自眼内。
		const bool bLeftEye = std::string(Camera.Camera) == "front_left";
		const bool bRightEye = std::string(Camera.Camera) == "front_right";
		const float HalfSpan = (bLeftEye || bRightEye) ? 0.5f : 1.0f;
		const float HalfOrigin = bRightEye ? 0.5f : 0.0f;
		const float Travel = std::fmod(std::fmod(Device.Phase + Camera.Offset, 1.0f) + 1.0f, 1.0f);

		FFusedTarget Moving;
		Moving.ClassId = 2;
		Moving.Score = 0.86f;
		Moving.Width = 0.12f * HalfSpan;
		Moving.Height = 0.24f;
		Moving.X = HalfOrigin + Travel * (HalfSpan - Moving.Width);
		Moving.Y = 0.46f;
		Moving.bHasTrackId = true;
		Moving.TrackId = Device.SessionId * 10 + 1;
		Moving.bHas3D = true;
		Moving.CameraSourceId = Camera.Camera;
		Moving.PositionX = (Travel - 0.5f) * 8.0f;
		Moving.PositionY = 6.0f;
		Moving.VelocityX = 1.2f;
		Moving.bHas3D = true;
		Snapshot.Targets.push_back(Moving);

		FFusedTarget Parked;
		Parked.ClassId = 1;
		Parked.Score = 0.62f;
		Parked.Width = 0.08f * HalfSpan;
		Parked.Height = 0.16f;
		Parked.X = HalfOrigin + HalfSpan * 0.14f;
		Parked.Y = 0.60f;
		Parked.bHasTrackId = true;
		Parked.TrackId = Device.SessionId * 10 + 2;
		Parked.CameraSourceId = Camera.Camera;
		Snapshot.Targets.push_back(Parked);

		const std::vector<uint8_t> Payload = EncodeFusedSnapshot(Snapshot);
		if (!Payload.empty())
		{
			EmitMessage(Device.SessionId, kFusedDetectionChannel, Payload.data(), Payload.size());
		}
	}
}

void FMockRtcTransport::EmitAudioFrames(FDevice& Device, uint64_t NowMs)
{
	// 模拟远端座舱回传音频：48kHz / 双声道 / 16bit，20ms 一帧的低音量正弦。
	// 频率随油门变化，便于在音频调试与自检里确认“收到的音频在动”。
	const int32_t FramesPerChunk = kMockAudioSampleRate * kAudioIntervalMs / 1000;
	constexpr double kTwoPi = 6.28318530717958647692;
	const double Frequency = 220.0 + static_cast<double>(Device.Throttle) * 660.0;
	const double Amplitude = 2200.0;
	const double PhaseStep = kTwoPi * Frequency / static_cast<double>(kMockAudioSampleRate);

	FRtcAudioFrame Frame;
	Frame.SessionId = Device.SessionId;
	Frame.SourceId = "console_audio";
	Frame.SampleRate = kMockAudioSampleRate;
	Frame.Channels = kMockAudioChannels;
	Frame.BitsPerSample = 16;
	Frame.NumberOfFrames = FramesPerChunk;
	Frame.Buffer.resize(static_cast<std::size_t>(FramesPerChunk) * kMockAudioChannels * 2);

	uint8_t* Out = Frame.Buffer.data();
	for (int32_t Index = 0; Index < FramesPerChunk; ++Index)
	{
		const int16_t Sample = static_cast<int16_t>(std::sin(Device.AudioPhase) * Amplitude);
		for (int32_t Channel = 0; Channel < kMockAudioChannels; ++Channel)
		{
			Out[0] = static_cast<uint8_t>(Sample & 0xff);
			Out[1] = static_cast<uint8_t>((static_cast<uint16_t>(Sample) >> 8) & 0xff);
			Out += 2;
		}
		Device.AudioPhase += PhaseStep;
		if (Device.AudioPhase > kTwoPi)
		{
			Device.AudioPhase -= kTwoPi;
		}
	}

	EmitAudioFrame(Frame);
	(void)NowMs;
}

void FMockRtcTransport::EmitNetStats(FDevice& Device, uint64_t NowMs)
{
	FRtcNetStats Stats;
	Stats.SessionId = Device.SessionId;
	Stats.SourceId = "stereo";
	Stats.bInput = false;
	Stats.Width = kStereoWidth;
	Stats.Height = kStereoHeight;
	Stats.Fps = 6;
	Stats.BitrateBps = static_cast<uint64_t>(kStereoWidth) * kStereoHeight * 6 / 40;
	Stats.LossRate = 0;
	Stats.DelayMs = 22 + (Device.SessionId % 7);
	Stats.KeyFrameCount = 1 + static_cast<uint32_t>(NowMs / 3000);
	Stats.NackCount = static_cast<uint32_t>(NowMs / 5000);
	Stats.CodecName = "H264";
	Stats.NetworkMs = 18.0 + static_cast<double>(Device.SessionId % 5);
	Stats.JitterBufferMs = 34.0;
	Stats.DecodeMs = 6.0;
	Stats.EstimatedReceiveMs = Stats.NetworkMs + Stats.JitterBufferMs + Stats.DecodeMs;
	IRtcTransport::EmitNetStats(Stats);
}

void FMockRtcTransport::HandleDriveCommand(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs)
{
	if (!Device.Gate.bStarted())
	{
		Device.Gate.Start(NowMs);
	}
	FDriveReceiveResult Result = Device.Gate.Accept(Envelope.Seq, Envelope.DriveCommand, NowMs);
	if (Result.Status == EDriveReceiveStatus::WatchdogExpired)
	{
		// 操作台在接管开始时总会先发一帧停车指令，用 Recover 恢复。
		Result = Device.Gate.Recover(Envelope.Seq, Envelope.DriveCommand, NowMs);
	}
	if (Result.Status == EDriveReceiveStatus::Accepted)
	{
		Device.LastDriveSeq = Envelope.Seq;
		Device.Throttle = Envelope.DriveCommand.DriveDirection == EDriveDirection::Stop
			? 0.0f
			: Envelope.DriveCommand.Throttle;
	}
}

void FMockRtcTransport::HandleSetGear(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs)
{
	const FSetGear& Request = Envelope.SetGear;
	const bool bAccepted = Device.Gate.bStarted() && !Device.Gate.bWatchdogStopped();
	if (bAccepted)
	{
		Device.Gear = Request.Gear;
	}
	SendAck(Device, Request.RequestId, bAccepted,
		bAccepted ? EErrorCode::None : EErrorCode::InvalidState, NowMs);
}

void FMockRtcTransport::HandleDogAction(FDevice& Device, const FVehicleEnvelope& Envelope, uint64_t NowMs)
{
	const bool bAccepted = Device.Gate.bStarted();
	SendAck(Device, Envelope.DogAction.RequestId, bAccepted,
		bAccepted ? EErrorCode::None : EErrorCode::InvalidState, NowMs);
}

void FMockRtcTransport::SendAck(FDevice& Device, uint64_t RequestId, bool bAccepted,
	EErrorCode Code, uint64_t NowMs)
{
	FEventAck Ack;
	Ack.RequestId = RequestId;
	Ack.bAccepted = bAccepted;
	Ack.ErrorCode = Code;
	Ack.ActiveGear = Device.Gear;
	const FEncodeResult Encoded = EncodeEventAck(++Device.StateSeq, Ack);
	if (Encoded)
	{
		EmitMessage(Device.SessionId, kVehicleEventChannel, Encoded.Payload.data(), Encoded.Payload.size());
	}
	(void)NowMs;
}

std::unique_ptr<IRtcTransport> MakeMockRtcTransport()
{
	return std::unique_ptr<IRtcTransport>(new FMockRtcTransport());
}

} // namespace console
} // namespace dozer
