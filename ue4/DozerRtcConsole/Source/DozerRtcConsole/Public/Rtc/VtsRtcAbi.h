// Copyright (c) 2026.
// vtsrtc C ABI 的最小内联声明（只保留 UE 控制台用到的部分）。
//
// 与 vendor/rtc-framework/vtsrtc/src/c_rtc.h 保持字段顺序、字节宽度和枚举值一致。
// vtsrtc 在本工程里是「运行期动态加载」的（vtsrtc.dll）：这里不声明 RTC_API 导出
// 函数原型，只用函数指针类型在运行时解析，从而：
//   1. UE4 模块在没有任何 vtsrtc 库时也能正常编译、链接（找不到库就回退模拟端）；
//   2. 避免直接 include 原头文件时，其全局枚举 Video/Audio/data 与 Engine 里的
//      Audio/Video 命名空间发生符号冲突。
//
// 枚举参数统一用 int32_t 表示：C 枚举在 MSVC x64 上就是 4 字节，ABI 一致。
#pragma once

#include <cstddef>
#include <cstdint>

namespace dozer
{
namespace console
{
namespace vtsrtc
{

using RtcSessionId = uint32_t;

enum ERtcRoomType : int32_t
{
	VideoBroadcasting = 0,
	VideoConference = 1,
};

enum ERtcRoomOperation : int32_t
{
	RoomNew = 0,
	RoomDelete = 1,
};

enum ERtcP2PState : int32_t
{
	P2PNew = 0,
	P2PConnecting,
	P2PConnected,
	P2PDisconnected,
	P2PFailed,
	P2PClosed,
};

enum ERtcDataChannelState : int32_t
{
	DataChannelConnecting = 0,
	DataChannelOpen,
	DataChannelClosing,
	DataChannelClosed,
};

enum ERtcServerConnectionState : int32_t
{
	ServerConnecting = 0,
	ServerConnected,
	ServerLogined,
	ServerDisconnected,
	ServerReconnecting,
};

enum ERtcErrorCode : int32_t
{
	OK = 0,
	InternalError,
	RoomNotExisted,
	RoomAlreadyExisted,
	AgentAlreadyInRoom,
	AgentNotLogined,
	AgentNotInited,
	Failed,
};

enum ERtcPriorityType : int32_t
{
	VeryLow = 0,
	Low,
	Medium,
	High,
};

enum ERtcMediaSourceType : int32_t
{
	RtcSource = 0,
	SRSSource = 1,
};

// C 头里 typedef struct RtcRoom { char* roomid; RtcRoomType room_type;
// RtcSessionId* sessionids; size_t sz_sessionids; RtcSessionId broadcaster_sessionid; }
struct RtcRoom
{
	char* roomid;
	int32_t room_type;
	RtcSessionId* sessionids;
	std::size_t sz_sessionids;
	RtcSessionId broadcaster_sessionid;
};
using RtcRooms = RtcRoom*;

struct RtcVideoDelayStatsV1
{
	std::size_t struct_size;
	double network_ms;
	double jitter_buffer_ms;
	double decode_ms;
	double estimated_receive_ms;
};

// ---- 回调函数指针（与 c_rtc.h 的 typedef 一一对应）----
using RoomHandler = void (*)(int32_t Operation, char* RoomId);
using P2PStateHandler = void (*)(RtcSessionId SessionId, int32_t State);
using DataChannelStateHandler = void (*)(RtcSessionId SessionId, const char* Label, int32_t State);
using ServerConnectionStateHandler = void (*)(int32_t State);
using RecvMessageHandler = void (*)(RtcSessionId SessionId, const char* Label, const char* Message, std::size_t Size);
using RecvAudioFrameHandler = void (*)(RtcSessionId SessionId, const char* AudioSourceId,
	int32_t MediaSourceType, std::size_t BitsPerSample, std::size_t SampleRate,
	std::size_t NumberOfChannels, std::size_t NumberOfFrames, const void* AudioData, std::size_t Size);
using RecvFrameHandler = void (*)(RtcSessionId SessionId, const char* VideoSourceId,
	int32_t MediaSourceType, std::size_t Width, std::size_t Height, std::size_t Dimension,
	const unsigned char* Buffer, std::size_t Size);
using SRSStateHandler = void (*)(char* StreamUrl, int32_t State);
using SRSResponseHandler = void (*)(char* StreamUrl, int32_t Response);
using VideoDelayStatsHandlerV1 = void (*)(RtcSessionId SessionId, const char* VideoSourceId,
	const RtcVideoDelayStatsV1* Stats);

// C 头里 RtcInitParams 共 11 个指针字段，顺序不能变。
struct RtcInitParams
{
	const char* config_filepath;
	RoomHandler room_handler;
	P2PStateHandler P2P_state_handler;
	DataChannelStateHandler datachannel_state_handler;
	ServerConnectionStateHandler serverconnection_state_handler;
	SRSStateHandler SRS_state_handler;
	SRSResponseHandler SRS_response_handler;
	RecvMessageHandler recv_msg_handler;
	RecvAudioFrameHandler recv_audioframe_handler;
	RecvFrameHandler recv_frame_handler;
	void* channel_network_stats_handler; // 本工程暂不消费网络统计，置空
};

// ---- 运行时解析的导出函数指针类型 ----
using PFN_RtcInitAgentV2 = int32_t (*)(RtcInitParams& Params);
using PFN_RtcDestoryAgent = void (*)();
using PFN_RtcSetVideoDelayStatsHandlerV1 = void (*)(VideoDelayStatsHandlerV1 Handler);
using PFN_RtcOpenRoom = int32_t (*)(char* RoomId, int32_t RoomType, bool Force);
using PFN_RtcCloseRoom = int32_t (*)(char* RoomId);
using PFN_RtcJoinRoom = int32_t (*)(char* RoomId);
using PFN_RtcLeaveRoom = int32_t (*)();
using PFN_RtcQueryRooms = int32_t (*)(RtcRooms* Rooms, std::size_t* Count);
using PFN_RtcDestoryRooms = void (*)(RtcRooms Rooms, std::size_t Count);
using PFN_RtcSendData = int32_t (*)(RtcSessionId SessionId, const char* Label, const char* Message, std::size_t Size);
using PFN_RtcAddDataChannel = int32_t (*)(const char* Label, int32_t Priority, bool Ordered, int MaxRetransmits);
using PFN_RtcErrorMessage = const char* (*)(int32_t Code);

} // namespace vtsrtc
} // namespace console
} // namespace dozer
