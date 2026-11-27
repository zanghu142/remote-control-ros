// Copyright (c) 2026.
// 真实 vtsrtc 传输层实现，见 Rtc/VtsRtcTransport.h。
#include "Rtc/VtsRtcTransport.h"

#include "Rtc/VtsRtcAbi.h"
#include "DozerRtcConsole.h"

#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace dozer
{
namespace console
{

namespace
{

struct FVtsRtcFunctions
{
	vtsrtc::PFN_RtcInitAgentV2 RtcInitAgentV2 = nullptr;
	vtsrtc::PFN_RtcDestoryAgent RtcDestoryAgent = nullptr;
	vtsrtc::PFN_RtcSetVideoDelayStatsHandlerV1 RtcSetVideoDelayStatsHandlerV1 = nullptr;
	vtsrtc::PFN_RtcOpenRoom RtcOpenRoom = nullptr;
	vtsrtc::PFN_RtcCloseRoom RtcCloseRoom = nullptr;
	vtsrtc::PFN_RtcJoinRoom RtcJoinRoom = nullptr;
	vtsrtc::PFN_RtcLeaveRoom RtcLeaveRoom = nullptr;
	vtsrtc::PFN_RtcQueryRooms RtcQueryRooms = nullptr;
	vtsrtc::PFN_RtcDestoryRooms RtcDestoryRooms = nullptr;
	vtsrtc::PFN_RtcSendData RtcSendData = nullptr;
	vtsrtc::PFN_RtcAddDataChannel RtcAddDataChannel = nullptr;
	vtsrtc::PFN_RtcErrorMessage RtcErrorMessage = nullptr;
};

ERtcP2PState MapP2PState(int32_t State)
{
	switch (State)
	{
	case vtsrtc::P2PNew:
	case vtsrtc::P2PConnecting: return ERtcP2PState::Connecting;
	case vtsrtc::P2PConnected: return ERtcP2PState::Connected;
	case vtsrtc::P2PDisconnected: return ERtcP2PState::Disconnected;
	case vtsrtc::P2PFailed: return ERtcP2PState::Failed;
	case vtsrtc::P2PClosed: return ERtcP2PState::Closed;
	default: return ERtcP2PState::Connecting;
	}
}

ERtcChannelState MapChannelState(int32_t State)
{
	switch (State)
	{
	case vtsrtc::DataChannelConnecting: return ERtcChannelState::Connecting;
	case vtsrtc::DataChannelOpen: return ERtcChannelState::Open;
	case vtsrtc::DataChannelClosing:
	case vtsrtc::DataChannelClosed: return ERtcChannelState::Closed;
	default: return ERtcChannelState::Closed;
	}
}

ERtcServerState MapServerState(int32_t State)
{
	switch (State)
	{
	case vtsrtc::ServerConnecting:
	case vtsrtc::ServerConnected: return ERtcServerState::Connecting;
	case vtsrtc::ServerLogined: return ERtcServerState::Logined;
	case vtsrtc::ServerDisconnected: return ERtcServerState::Disconnected;
	case vtsrtc::ServerReconnecting: return ERtcServerState::Reconnecting;
	default: return ERtcServerState::Disconnected;
	}
}

inline uint8_t ClampByte(int V) { return static_cast<uint8_t>(V < 0 ? 0 : (V > 255 ? 255 : V)); }

// 该 Windows vtsrtc.dll 的 RecvFrameHandler 输出 4 字节/像素，但字节序是 A,R,G,B（alpha 在首字节），
// 直接当 BGRA 上传会把 255 的 alpha 当成蓝色 -> 整屏偏蓝。这里转换成 BGRA(B,G,R,A)。
void ConvertArgbToBgra(const uint8_t* Src, std::size_t PixelCount, std::vector<uint8_t>& Out)
{
	Out.resize(PixelCount * 4);
	for (std::size_t i = 0; i < PixelCount; ++i)
	{
		const uint8_t* S = Src + i * 4;
		uint8_t* D = Out.data() + i * 4;
		D[0] = S[3];
		D[1] = S[2];
		D[2] = S[1];
		D[3] = S[0];
	}
}

// 兼容某些构建直接给 I420(YUV420p) 的情况：BT.601 limited-range 转 BGRA。
void ConvertI420ToBgra(const uint8_t* Src, int Width, int Height, std::vector<uint8_t>& Out)
{
	Out.resize(static_cast<std::size_t>(Width) * Height * 4);
	const std::size_t YSize = static_cast<std::size_t>(Width) * Height;
	const uint8_t* Y = Src;
	const uint8_t* U = Src + YSize;
	const int HalfW = (Width + 1) / 2;
	const int HalfH = (Height + 1) / 2;
	const uint8_t* V = U + static_cast<std::size_t>(HalfW) * HalfH;
	for (int y = 0; y < Height; ++y)
	{
		for (int x = 0; x < Width; ++x)
		{
			const int Yv = Y[static_cast<std::size_t>(y) * Width + x];
			const int ui = (y / 2) * HalfW + (x / 2);
			const int Uv = static_cast<int>(U[ui]) - 128;
			const int Vv = static_cast<int>(V[ui]) - 128;
			int C = Yv - 16;
			if (C < 0) { C = 0; }
			const int R = (298 * C + 409 * Vv + 128) >> 8;
			const int G = (298 * C - 100 * Uv - 208 * Vv + 128) >> 8;
			const int B = (298 * C + 516 * Uv + 128) >> 8;
			uint8_t* D = Out.data() + (static_cast<std::size_t>(y) * Width + x) * 4;
			D[0] = ClampByte(B);
			D[1] = ClampByte(G);
			D[2] = ClampByte(R);
			D[3] = 255;
		}
	}
}

// 按候选顺序加载 vtsrtc 动态库；成功返回句柄，失败返回 nullptr。
void* TryLoadVtsRtcLibrary(const std::string& ExplicitPath)
{
	TArray<FString> Candidates;
	auto AddCandidate = [&Candidates](const FString& Path)
	{
		if (!Path.IsEmpty())
		{
			Candidates.AddUnique(Path);
		}
	};

	if (!ExplicitPath.empty())
	{
		AddCandidate(FString(UTF8_TO_TCHAR(ExplicitPath.c_str())));
	}
	AddCandidate(FPlatformMisc::GetEnvironmentVariable(TEXT("DOZER_VTSRTC_DLL")));
	AddCandidate(TEXT("vtsrtc.dll"));
	AddCandidate(TEXT("libvtsrtc.dll"));
	AddCandidate(FPaths::Combine(FPaths::LaunchDir(), TEXT("vtsrtc.dll")));
	AddCandidate(FPaths::Combine(FPaths::ProjectDir(), TEXT("vtsrtc.dll")));
	AddCandidate(FPaths::Combine(FPaths::ProjectDir(), TEXT("Binaries/Win64/vtsrtc.dll")));
	AddCandidate(FPaths::Combine(FPaths::ProjectDir(), TEXT("Source/DozerRtcConsole/ThirdParty/VTSRTC/lib/vtsrtc.dll")));

	for (const FString& Candidate : Candidates)
	{
		if (void* Handle = FPlatformProcess::GetDllHandle(*Candidate))
		{
			UE_LOG(LogRtcConsole, Log, TEXT("vtsrtc 运行库已加载：%s"), *Candidate);
			return Handle;
		}
	}
	return nullptr;
}

// 固定从 Content/Common/rtc.cfg 读取；找不到则报错（不再自动生成，也不再读设置里的路径）。
std::string ResolveConfigPath(const FRtcConfig& Config)
{
	(void)Config;
	const FString Path = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectContentDir() / TEXT("Common/rtc.cfg"));
	if (!FPaths::FileExists(Path))
	{
		UE_LOG(LogRtcConsole, Error, TEXT("未找到 rtc.cfg：%s"), *Path);
		return std::string();
	}
	UE_LOG(LogRtcConsole, Log, TEXT("使用 rtc.cfg：%s"), *Path);
	return TCHAR_TO_UTF8(*Path);
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// FVtsRtcTransport
// ---------------------------------------------------------------------------
class FVtsRtcTransport final : public IRtcTransport
{
public:
	FVtsRtcTransport(void* InDll, const FVtsRtcFunctions& InFunctions)
		: Dll(InDll), Functions(InFunctions)
	{
	}

	~FVtsRtcTransport() override
	{
		Shutdown();
	}

	void Start(const FRtcConfig& InConfig) override;
	void Shutdown() override;
	void Tick(float DeltaSeconds) override { (void)DeltaSeconds; }

	void OpenRoom(const std::string& RoomId) override;
	void CloseRoom(const std::string& RoomId) override;
	void QueryRooms() override;
	void JoinRoom(const std::string& RoomId) override;
	void LeaveRoom() override;

	bool SendData(uint32_t SessionId, const std::string& Label,
		const uint8_t* Data, std::size_t Size) override;
	void SetVideoSource(const std::string& SourceId) override { (void)SourceId; }

private:
	static void OnRoomCb(int32_t Operation, char* RoomId);
	static void OnP2PCb(uint32_t SessionId, int32_t State);
	static void OnChannelCb(uint32_t SessionId, const char* Label, int32_t State);
	static void OnServerCb(int32_t State);
	static void OnMessageCb(uint32_t SessionId, const char* Label, const char* Message, std::size_t Size);
	static void OnAudioCb(uint32_t SessionId, const char* AudioSourceId, int32_t MediaSourceType,
		std::size_t BitsPerSample, std::size_t SampleRate, std::size_t NumberOfChannels,
		std::size_t NumberOfFrames, const void* AudioData, std::size_t Size);
	static void OnFrameCb(uint32_t SessionId, const char* VideoSourceId, int32_t MediaSourceType,
		std::size_t Width, std::size_t Height, std::size_t Dimension,
		const unsigned char* Buffer, std::size_t Size);
	static void OnDelayStatsCb(uint32_t SessionId, const char* VideoSourceId,
		const vtsrtc::RtcVideoDelayStatsV1* Stats);

	void AddDataChannel(const char* Label, int32_t Priority, bool bOrdered, int MaxRetransmits);
	void LogCode(const char* Action, int32_t Code) const;

	static FVtsRtcTransport* Active;

	void* Dll = nullptr;
	FVtsRtcFunctions Functions;
	FRtcConfig Config;
	std::string ConfigPathStorage;
	bool bInited = false;
	uint64_t FrameSeq = 0;
	// 视频像素格式：-1 未知；1=BGRA；2=ARGB(alpha 在首字节，需转 BGRA)；3=I420。
	int32 PixelFormat = -1;
};

FVtsRtcTransport* FVtsRtcTransport::Active = nullptr;

void FVtsRtcTransport::LogCode(const char* Action, int32_t Code) const
{
	const char* Text = Functions.RtcErrorMessage ? Functions.RtcErrorMessage(Code) : "";
	UE_LOG(LogRtcConsole, Log, TEXT("vtsrtc %s -> %d(%s)"),
		UTF8_TO_TCHAR(Action), Code, UTF8_TO_TCHAR(Text ? Text : ""));
}

void FVtsRtcTransport::AddDataChannel(const char* Label, int32_t Priority, bool bOrdered, int MaxRetransmits)
{
	if (Functions.RtcAddDataChannel == nullptr)
	{
		return;
	}
	const int32_t Code = Functions.RtcAddDataChannel(Label, Priority, bOrdered, MaxRetransmits);
	if (Code != vtsrtc::OK)
	{
		LogCode(Label, Code);
	}
}

void FVtsRtcTransport::Start(const FRtcConfig& InConfig)
{
	Config = InConfig;
	if (Functions.RtcInitAgentV2 == nullptr)
	{
		return;
	}

	ConfigPathStorage = ResolveConfigPath(Config);
	if (ConfigPathStorage.empty())
	{
		UE_LOG(LogRtcConsole, Error, TEXT("vtsrtc 未启动：Content/Common/rtc.cfg 缺失"));
		return;
	}

	vtsrtc::RtcInitParams Params;
	std::memset(&Params, 0, sizeof(Params));
	Params.config_filepath = ConfigPathStorage.c_str();
	Params.room_handler = &FVtsRtcTransport::OnRoomCb;
	Params.P2P_state_handler = &FVtsRtcTransport::OnP2PCb;
	Params.datachannel_state_handler = &FVtsRtcTransport::OnChannelCb;
	Params.serverconnection_state_handler = &FVtsRtcTransport::OnServerCb;
	Params.recv_msg_handler = &FVtsRtcTransport::OnMessageCb;
	Params.recv_audioframe_handler = &FVtsRtcTransport::OnAudioCb;
	Params.recv_frame_handler = &FVtsRtcTransport::OnFrameCb;
	Params.channel_network_stats_handler = nullptr;

	Active = this;
	const int32_t Code = Functions.RtcInitAgentV2(Params);
	LogCode("RtcInitAgentV2", Code);
	if (Code != vtsrtc::OK)
	{
		Active = nullptr;
		return;
	}
	bInited = true;

	if (Functions.RtcSetVideoDelayStatsHandlerV1 != nullptr)
	{
		Functions.RtcSetVideoDelayStatsHandlerV1(&FVtsRtcTransport::OnDelayStatsCb);
	}

	// 加入房间的一端（操作台）负责声明这些数据通道；可靠/有序按协议要求设置。
	AddDataChannel("vehicle.control.v1", vtsrtc::High, false, 0);
	AddDataChannel("vehicle.event.v1", vtsrtc::High, true, -1);
	AddDataChannel("vehicle.state.v1", vtsrtc::Medium, false, 0);
	AddDataChannel("video.view_control.v1", vtsrtc::High, true, -1);
	AddDataChannel("device.identity.v1", vtsrtc::Medium, true, -1);
	AddDataChannel("perception.fused.v1", vtsrtc::Medium, false, 0);
}

void FVtsRtcTransport::Shutdown()
{
	if (bInited && Functions.RtcDestoryAgent != nullptr)
	{
		Functions.RtcDestoryAgent();
		bInited = false;
	}
	if (Active == this)
	{
		Active = nullptr;
	}
	if (Dll != nullptr)
	{
		FPlatformProcess::FreeDllHandle(Dll);
		Dll = nullptr;
	}
}

void FVtsRtcTransport::OpenRoom(const std::string& RoomId)
{
	if (Functions.RtcOpenRoom == nullptr)
	{
		return;
	}
	LogCode("RtcOpenRoom", Functions.RtcOpenRoom(
		const_cast<char*>(RoomId.c_str()), vtsrtc::VideoBroadcasting, false));
}

void FVtsRtcTransport::CloseRoom(const std::string& RoomId)
{
	if (Functions.RtcCloseRoom == nullptr)
	{
		return;
	}
	LogCode("RtcCloseRoom", Functions.RtcCloseRoom(const_cast<char*>(RoomId.c_str())));
}

void FVtsRtcTransport::JoinRoom(const std::string& RoomId)
{
	if (Functions.RtcJoinRoom == nullptr)
	{
		return;
	}
	LogCode("RtcJoinRoom", Functions.RtcJoinRoom(const_cast<char*>(RoomId.c_str())));
}

void FVtsRtcTransport::LeaveRoom()
{
	if (Functions.RtcLeaveRoom == nullptr)
	{
		return;
	}
	LogCode("RtcLeaveRoom", Functions.RtcLeaveRoom());
}

void FVtsRtcTransport::QueryRooms()
{
	if (Functions.RtcQueryRooms == nullptr)
	{
		return;
	}
	vtsrtc::RtcRooms Rooms = nullptr;
	std::size_t Count = 0;
	const int32_t Code = Functions.RtcQueryRooms(&Rooms, &Count);
	LogCode("RtcQueryRooms", Code);
	if (Code != vtsrtc::OK || Rooms == nullptr)
	{
		return;
	}

	std::vector<std::string> RoomIds;
	for (std::size_t Index = 0; Index < Count; ++Index)
	{
		if (Rooms[Index].roomid != nullptr)
		{
			RoomIds.emplace_back(Rooms[Index].roomid);
		}
	}
	if (Functions.RtcDestoryRooms != nullptr)
	{
		Functions.RtcDestoryRooms(Rooms, Count);
	}
	EmitRoomList(RoomIds);
}

bool FVtsRtcTransport::SendData(uint32_t SessionId, const std::string& Label,
	const uint8_t* Data, std::size_t Size)
{
	if (Functions.RtcSendData == nullptr || Data == nullptr || Size == 0)
	{
		return false;
	}
	const int32_t Code = Functions.RtcSendData(SessionId, Label.c_str(),
		reinterpret_cast<const char*>(Data), Size);
	return Code == vtsrtc::OK;
}

// ---- 回调：vtsrtc 内部线程触发，转发到 IRtcTransport 的 EmitXxx ----
void FVtsRtcTransport::OnRoomCb(int32_t Operation, char* RoomId)
{
	FVtsRtcTransport* Self = FVtsRtcTransport::Active;
	if (Self == nullptr)
	{
		return;
	}
	Self->EmitRoomEvent(Operation == vtsrtc::RoomDelete ? "close" : "open",
		RoomId != nullptr ? RoomId : "");
}

void FVtsRtcTransport::OnP2PCb(uint32_t SessionId, int32_t State)
{
	if (FVtsRtcTransport* Self = FVtsRtcTransport::Active)
	{
		Self->EmitP2PState(SessionId, MapP2PState(State));
	}
}

void FVtsRtcTransport::OnChannelCb(uint32_t SessionId, const char* Label, int32_t State)
{
	if (FVtsRtcTransport* Self = FVtsRtcTransport::Active)
	{
		Self->EmitChannelState(SessionId, Label != nullptr ? Label : "", MapChannelState(State));
	}
}

void FVtsRtcTransport::OnServerCb(int32_t State)
{
	if (FVtsRtcTransport* Self = FVtsRtcTransport::Active)
	{
		Self->EmitServerState(MapServerState(State));
	}
}

void FVtsRtcTransport::OnMessageCb(uint32_t SessionId, const char* Label, const char* Message, std::size_t Size)
{
	if (FVtsRtcTransport* Self = FVtsRtcTransport::Active)
	{
		Self->EmitMessage(SessionId, Label != nullptr ? Label : "",
			reinterpret_cast<const uint8_t*>(Message), Size);
	}
}

void FVtsRtcTransport::OnAudioCb(uint32_t SessionId, const char* AudioSourceId, int32_t MediaSourceType,
	std::size_t BitsPerSample, std::size_t SampleRate, std::size_t NumberOfChannels,
	std::size_t NumberOfFrames, const void* AudioData, std::size_t Size)
{
	(void)MediaSourceType;
	FVtsRtcTransport* Self = FVtsRtcTransport::Active;
	if (Self == nullptr || AudioData == nullptr || Size == 0)
	{
		return;
	}
	FRtcAudioFrame Frame;
	Frame.SessionId = SessionId;
	Frame.SourceId = AudioSourceId != nullptr ? AudioSourceId : "";
	Frame.SampleRate = static_cast<int32_t>(SampleRate);
	Frame.Channels = static_cast<int32_t>(NumberOfChannels);
	Frame.BitsPerSample = static_cast<int32_t>(BitsPerSample);
	Frame.NumberOfFrames = static_cast<int32_t>(NumberOfFrames);
	const uint8_t* Bytes = reinterpret_cast<const uint8_t*>(AudioData);
	Frame.Buffer.assign(Bytes, Bytes + Size);
	Self->EmitAudioFrame(Frame);
}

void FVtsRtcTransport::OnFrameCb(uint32_t SessionId, const char* VideoSourceId, int32_t MediaSourceType,
	std::size_t Width, std::size_t Height, std::size_t Dimension,
	const unsigned char* Buffer, std::size_t Size)
{
	(void)MediaSourceType;
	FVtsRtcTransport* Self = FVtsRtcTransport::Active;
	if (Self == nullptr || Buffer == nullptr || Size == 0 || Width == 0 || Height == 0)
	{
		return;
	}
	FRtcVideoFrame Frame;
	Frame.SessionId = SessionId;
	Frame.SourceId = VideoSourceId != nullptr ? VideoSourceId : "";
	Frame.Width = static_cast<int32_t>(Width);
	Frame.Height = static_cast<int32_t>(Height);
	Frame.FrameSeq = ++Self->FrameSeq;

	const std::size_t PixelCount = Width * Height;
	if (Dimension == 4 && Size >= PixelCount * 4)
	{
		if (Self->PixelFormat < 0)
		{
			// 采样判定 alpha 常量的位置：首字节恒 255 -> ARGB(A 在首)；尾字节恒 255 -> BGRA。
			const std::size_t Step = PixelCount > 512 ? PixelCount / 512 : 1;
			int CountFirst = 0;
			int CountLast = 0;
			for (std::size_t p = 0; p < PixelCount; p += Step)
			{
				const uint8_t* Px = Buffer + p * 4;
				if (Px[0] == 255) { ++CountFirst; }
				if (Px[3] == 255) { ++CountLast; }
			}
			Self->PixelFormat = CountFirst > CountLast ? 2 : 1;
			UE_LOG(LogRtcConsole, Log, TEXT("vtsrtc 视频像素格式：%s"),
				Self->PixelFormat == 2 ? TEXT("ARGB(alpha 在首字节，已转 BGRA)") : TEXT("BGRA"));
		}
		if (Self->PixelFormat == 2)
		{
			ConvertArgbToBgra(Buffer, PixelCount, Frame.Buffer);
		}
		else
		{
			Frame.Buffer.assign(Buffer, Buffer + PixelCount * 4);
		}
		Frame.Dimension = 4;
	}
	else if (Size >= PixelCount * 3 / 2)
	{
		if (Self->PixelFormat < 0)
		{
			Self->PixelFormat = 3;
			UE_LOG(LogRtcConsole, Log, TEXT("vtsrtc 视频像素格式：I420(YUV420p，已转 BGRA)"));
		}
		ConvertI420ToBgra(Buffer, Frame.Width, Frame.Height, Frame.Buffer);
		Frame.Dimension = 4;
	}
	else
	{
		Frame.Buffer.assign(Buffer, Buffer + Size);
		Frame.Dimension = static_cast<int32_t>(Dimension);
	}

	// 调试：-RtcDumpFrame 时把“转换后”的第一帧存到 Saved，便于离线核对颜色。
	static bool bFrameDumped = false;
	if (!bFrameDumped && Frame.Dimension == 4 && FParse::Param(FCommandLine::Get(), TEXT("RtcDumpFrame")))
	{
		bFrameDumped = true;
		const FString DumpPath = FPaths::ConvertRelativePathToFull(
			FPaths::ProjectSavedDir() / TEXT("rtc_frame_dump.bgra"));
		if (FFileHelper::SaveArrayToFile(
			TArray<uint8>(Frame.Buffer.data(), static_cast<int32>(Frame.Buffer.size())), *DumpPath))
		{
			UE_LOG(LogRtcConsole, Log, TEXT("已 dump 转换后帧：%s (%d 字节, %dx%d)"),
				*DumpPath, static_cast<int32>(Frame.Buffer.size()), Frame.Width, Frame.Height);
		}
	}

	Self->EmitFrame(Frame);
}

void FVtsRtcTransport::OnDelayStatsCb(uint32_t SessionId, const char* VideoSourceId,
	const vtsrtc::RtcVideoDelayStatsV1* Stats)
{
	// 目前只把网络延时接到 NetStats（其它字段留空），用于诊断页展示。
	(void)VideoSourceId;
	FVtsRtcTransport* Self = FVtsRtcTransport::Active;
	if (Self == nullptr || Stats == nullptr)
	{
		return;
	}
	FRtcNetStats NetStats;
	NetStats.SessionId = SessionId;
	NetStats.bInput = false;
	NetStats.NetworkMs = Stats->network_ms;
	NetStats.JitterBufferMs = Stats->jitter_buffer_ms;
	NetStats.DecodeMs = Stats->decode_ms;
	NetStats.EstimatedReceiveMs = Stats->estimated_receive_ms;
	if (Self->OnNetStats)
	{
		Self->OnNetStats(NetStats);
	}
}

// ---------------------------------------------------------------------------
// 工厂 / 探测
// ---------------------------------------------------------------------------
std::unique_ptr<IRtcTransport> MakeVtsRtcTransport(const FRtcConfig& Config)
{
	void* Dll = TryLoadVtsRtcLibrary(Config.LibraryPath);
	if (Dll == nullptr)
	{
		UE_LOG(LogRtcConsole, Warning,
			TEXT("未找到 vtsrtc 运行库（vtsrtc.dll），将回退到模拟端"));
		return nullptr;
	}

	FVtsRtcFunctions Functions;
	auto Resolve = [Dll](const TCHAR* Name) -> void*
	{
		return FPlatformProcess::GetDllExport(Dll, Name);
	};
	Functions.RtcInitAgentV2 = reinterpret_cast<vtsrtc::PFN_RtcInitAgentV2>(Resolve(TEXT("RtcInitAgentV2")));
	Functions.RtcDestoryAgent = reinterpret_cast<vtsrtc::PFN_RtcDestoryAgent>(Resolve(TEXT("RtcDestoryAgent")));
	Functions.RtcSetVideoDelayStatsHandlerV1 =
		reinterpret_cast<vtsrtc::PFN_RtcSetVideoDelayStatsHandlerV1>(Resolve(TEXT("RtcSetVideoDelayStatsHandlerV1")));
	Functions.RtcOpenRoom = reinterpret_cast<vtsrtc::PFN_RtcOpenRoom>(Resolve(TEXT("RtcOpenRoom")));
	Functions.RtcCloseRoom = reinterpret_cast<vtsrtc::PFN_RtcCloseRoom>(Resolve(TEXT("RtcCloseRoom")));
	Functions.RtcJoinRoom = reinterpret_cast<vtsrtc::PFN_RtcJoinRoom>(Resolve(TEXT("RtcJoinRoom")));
	Functions.RtcLeaveRoom = reinterpret_cast<vtsrtc::PFN_RtcLeaveRoom>(Resolve(TEXT("RtcLeaveRoom")));
	Functions.RtcQueryRooms = reinterpret_cast<vtsrtc::PFN_RtcQueryRooms>(Resolve(TEXT("RtcQueryRooms")));
	Functions.RtcDestoryRooms = reinterpret_cast<vtsrtc::PFN_RtcDestoryRooms>(Resolve(TEXT("RtcDestoryRooms")));
	Functions.RtcSendData = reinterpret_cast<vtsrtc::PFN_RtcSendData>(Resolve(TEXT("RtcSendData")));
	Functions.RtcAddDataChannel =
		reinterpret_cast<vtsrtc::PFN_RtcAddDataChannel>(Resolve(TEXT("RtcAddDataChannel")));
	Functions.RtcErrorMessage = reinterpret_cast<vtsrtc::PFN_RtcErrorMessage>(Resolve(TEXT("RtcErrorMessage")));

	if (Functions.RtcInitAgentV2 == nullptr || Functions.RtcDestoryAgent == nullptr ||
		Functions.RtcOpenRoom == nullptr || Functions.RtcCloseRoom == nullptr ||
		Functions.RtcJoinRoom == nullptr || Functions.RtcLeaveRoom == nullptr ||
		Functions.RtcQueryRooms == nullptr || Functions.RtcDestoryRooms == nullptr ||
		Functions.RtcSendData == nullptr || Functions.RtcAddDataChannel == nullptr)
	{
		UE_LOG(LogRtcConsole, Warning,
			TEXT("vtsrtc 运行库缺少必需符号，将回退到模拟端"));
		FPlatformProcess::FreeDllHandle(Dll);
		return nullptr;
	}

	return std::unique_ptr<IRtcTransport>(new FVtsRtcTransport(Dll, Functions));
}

bool IsVtsRtcRuntimeAvailable()
{
	void* Dll = TryLoadVtsRtcLibrary(std::string());
	if (Dll == nullptr)
	{
		return false;
	}
	const bool bHasInit = FPlatformProcess::GetDllExport(Dll, TEXT("RtcInitAgentV2")) != nullptr;
	FPlatformProcess::FreeDllHandle(Dll);
	return bHasInit;
}

} // namespace console
} // namespace dozer
