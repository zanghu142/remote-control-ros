// Copyright (c) 2026.
// 抽象自 dozer_rtc_console 使用的 vtsrtc C ABI（c_rtc.h: RtcOpenRoom / RtcSendData /
// OnRecvMessage / OnRecvFrame ...）。UE 工程不链接 vtsrtc，因此把回调式 C ABI
// 收敛成一个纯 C++ 接口；接真实 SDK 时只要实现 IRtcTransport，其余状态机与 UI 不动。
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dozer
{
namespace console
{

enum class ERtcServerState
{
	Disconnected,
	Connecting,
	Logined,
	Reconnecting,
	Failed,
};

enum class ERtcP2PState
{
	Connecting,
	Connected,
	Disconnected,
	Closed,
	Failed,
};

enum class ERtcChannelState
{
	Connecting,
	Open,
	Closed,
	ClosedByPeer,
};

struct FRtcIceServer
{
	std::vector<std::string> Urls;
	std::string Username;
	std::string Credential;
};

struct FRtcConfig
{
	std::string ApiServer = "127.0.0.1:9090";
	std::string SignalingServer = "127.0.0.1:9090/signaling";
	bool bLan = false;
	std::vector<FRtcIceServer> IceServers;
	bool bUseMock = true;
	// 仅模拟端使用：房间内会出现的设备名（与 console.cfg 的 device_slots 一致）。
	std::vector<std::string> MockDeviceIds;
	// 仅 vtsrtc 端使用：rtc.cfg 路径（空则按 ApiServer/SignalingServer 生成临时配置）。
	std::string ConfigPath;
	// 仅 vtsrtc 端使用：vtsrtc 动态库路径（空则自动搜索 vtsrtc.dll）。
	std::string LibraryPath;
};

struct FRtcVideoFrame
{
	uint32_t SessionId = 0;
	std::string SourceId;
	int32_t Width = 0;
	int32_t Height = 0;
	int32_t Dimension = 0; // 4 表示 BGRA8
	uint64_t FrameSeq = 0;
	std::vector<uint8_t> Buffer;
};

struct FRtcAudioFrame
{
	uint32_t SessionId = 0;
	std::string SourceId;
	int32_t SampleRate = 48000;
	int32_t Channels = 2;
	int32_t BitsPerSample = 16;
	int32_t NumberOfFrames = 0;
	// 交错排列的 PCM 采样（16bit 小端），长度 = NumberOfFrames * Channels * BitsPerSample / 8。
	std::vector<uint8_t> Buffer;
};

struct FRtcNetStats
{
	uint32_t SessionId = 0;
	std::string SourceId;
	bool bInput = false;
	uint64_t BitrateBps = 0;
	uint32_t Width = 0;
	uint32_t Height = 0;
	uint32_t Fps = 0;
	uint32_t LossRate = 0;
	uint32_t DelayMs = 0;
	uint32_t KeyFrameCount = 0;
	uint32_t FirCount = 0;
	uint32_t PliCount = 0;
	uint32_t NackCount = 0;
	std::string CodecName;
	double NetworkMs = -1.0;
	double JitterBufferMs = -1.0;
	double DecodeMs = -1.0;
	double EstimatedReceiveMs = -1.0;
};

class IRtcTransport
{
public:
	virtual ~IRtcTransport() = default;

	virtual void Start(const FRtcConfig& Config) = 0;
	virtual void Shutdown() = 0;
	virtual void Tick(float DeltaSeconds) = 0;

	virtual void OpenRoom(const std::string& RoomId) = 0;
	virtual void CloseRoom(const std::string& RoomId) = 0;
	virtual void QueryRooms() = 0;
	virtual void JoinRoom(const std::string& RoomId) = 0;
	virtual void LeaveRoom() = 0;

	// 通过数据通道发送可靠消息，返回是否成功。
	virtual bool SendData(uint32_t SessionId, const std::string& Label,
		const uint8_t* Data, std::size_t Size) = 0;
	virtual void SetVideoSource(const std::string& SourceId) = 0;

	// ---- 回调：可能在任意线程触发，调用方需自行同步 ----
	std::function<void(ERtcServerState)> OnServerState;
	std::function<void(const std::string&, const std::string&)> OnRoomEvent; // (operation, room_id)
	std::function<void(uint32_t, ERtcP2PState)> OnP2PState;
	std::function<void(uint32_t, const std::string&, ERtcChannelState)> OnChannelState;
	std::function<void(uint32_t, const std::string&, const uint8_t*, std::size_t)> OnMessage;
	std::function<void(const FRtcVideoFrame&)> OnFrame;
	std::function<void(const std::vector<std::string>&)> OnRoomList;
	std::function<void(const FRtcNetStats&)> OnNetStats;
	std::function<void(const FRtcAudioFrame&)> OnAudioFrame;

protected:
	void EmitServerState(ERtcServerState State) const { if (OnServerState) OnServerState(State); }
	void EmitRoomEvent(const std::string& Operation, const std::string& RoomId) const
	{
		if (OnRoomEvent) OnRoomEvent(Operation, RoomId);
	}
	void EmitP2PState(uint32_t SessionId, ERtcP2PState State) const { if (OnP2PState) OnP2PState(SessionId, State); }
	void EmitChannelState(uint32_t SessionId, const std::string& Label, ERtcChannelState State) const
	{
		if (OnChannelState) OnChannelState(SessionId, Label, State);
	}
	void EmitMessage(uint32_t SessionId, const std::string& Label, const uint8_t* Data, std::size_t Size) const
	{
		if (OnMessage) OnMessage(SessionId, Label, Data, Size);
	}
	void EmitFrame(const FRtcVideoFrame& Frame) const { if (OnFrame) OnFrame(Frame); }
	void EmitRoomList(const std::vector<std::string>& Rooms) const { if (OnRoomList) OnRoomList(Rooms); }
	void EmitNetStats(const FRtcNetStats& Stats) const { if (OnNetStats) OnNetStats(Stats); }
	void EmitAudioFrame(const FRtcAudioFrame& Frame) const { if (OnAudioFrame) OnAudioFrame(Frame); }
};

// 内置模拟传输：不需要信令服务器即可跑通整套 UI / 协议 / 接管流程。
std::unique_ptr<IRtcTransport> MakeMockRtcTransport();

} // namespace console
} // namespace dozer
