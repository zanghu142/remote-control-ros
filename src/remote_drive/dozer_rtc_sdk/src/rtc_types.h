#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <functional>

#define VTS_RTC_NAMESPACE_BEGIN namespace vts_rtc {
#define VTS_RTC_NAMESPACE_END }

VTS_RTC_NAMESPACE_BEGIN

struct VideoDevice;
struct Room;
using SessionId = unsigned int;
using SessionIds = std::vector<SessionId>;
using RoomId = std::string;
using Rooms = std::map<RoomId, Room>;
using SRSSessionId = std::string;
using SRSStreamurl = std::string;
using AudioSourceId = std::string;
using VideoDevices = std::vector<VideoDevice>;
using VideoSourceId = std::string;
using MediaSourceId = std::string;
enum class MediaSourceType {
	Rtc = 0,
	SRS
};

enum class RoomOperation {
	New,
	Delete
};

enum class P2PState {
	New,
	Connecting,
	Connected,
	Disconnected,
	Failed,
	Closed
};

enum class DataChannelState {
	Connecting,
	Open,
	Closing,
	Closed
};

enum class ServerConnectionState {
	Connecting,
	Connected,
	Logined,
	Disconnected,
	Reconnecting
};

enum class SRSResponse {
	SRSOK = 0,
	SRSAuthFailed,
	SRSStreamNotExisted,
	SRSStreamAlreadyExisted,
};

enum class MediaChannelType {
	Video = 0,
	Audio,
	data
};

struct AudioNetStats {
	std::string sourceid = "";
	unsigned long int bitrate_bps = 0;
	int32_t packets_lost = 0;
	double jitter_ms = -1;
	double jitter_buffer_delay_ms = -1;
	uint64_t concealed_samples = 0;
	double concealed_sample_ratio = -1;
	double rtt_ms = -1;
	std::string codec_name;
};

struct VideoNetStats {
	std::string sourceid = "";

	unsigned int width = 0;
	unsigned int height = 0;
	unsigned long int bitrate_bps = 0;
	unsigned int fps = 0;
	unsigned int loss_rate = 0;
	unsigned int delay_ms = 0;
	double network_delay_ms = -1;
	double buffer_delay_ms = -1;
	double decode_delay_ms = -1;
	double estimated_delay_ms = -1;
	unsigned int key_frame_count = 0;

	unsigned int fir_count = 0;
	unsigned int pli_count = 0;
	unsigned int nack_count = 0;

	unsigned int packets_sent = 0;
	unsigned int packets_resent = 0;
	unsigned int packets_received = 0;
	unsigned int packets_lost = 0;

	std::string codec_name = "";
};

struct NetStats {
	bool input = false;
	AudioNetStats audio_stats;
	VideoNetStats video_stats;
};

// RoomOperation, RoomId
using RoomHandler = std::function<void(enum RoomOperation, const RoomId&)>;
// user related callback
// TO DO
using UserHandler = std::function<void()>;
// remote sessionId, P2PState
using P2PStateHandler = std::function<void(SessionId, enum P2PState)>;
// srs url, P2PState
using SRSStateHandler = std::function<void(SRSStreamurl, enum P2PState)>;
// srs url, SRSResponse
using SRSResponseHandler = std::function<void(SRSStreamurl, enum SRSResponse)>;
// remote sessionid, label, state
using DataChannelStateHandler =
	std::function<void(SessionId, const std::string&, enum DataChannelState)>;
// ServerConnectionState
using ServerConnectionStateHandler =
	std::function<void(enum ServerConnectionState)>;
// remote sessionid, label, message
using RecvMessageHandler = std::function<void(SessionId, const std::string&,
	const std::string&)>;
// AudioSourceId, MediaSourceType, bits_per_sample, sample_rate,
// number_of_channels, number_of_frames, audio_data
using RecvAudioFrameHandler = std::function<void(const SessionId,
	const AudioSourceId&, enum MediaSourceType, size_t, size_t, size_t, size_t, const void*)>;
// VideoSourceId, MediaSourceType, width, height, dimension, video_data
using RecvFrameHandler = std::function<void(const SessionId,
	const VideoSourceId&, enum MediaSourceType, size_t, size_t, size_t, const std::vector<unsigned char>&)>;
// VideoSourceId, MediaSourceType, width, height, dimension, video_data
using ChannelNetworkStatsHandler = std::function<void(const SessionId, const NetStats&)>;

struct EncodeParamsConfig {
	bool use_codec_pool = false;
	std::vector<unsigned int> codecs;
	std::pair<unsigned int, unsigned int> qp_range;
	std::pair<unsigned int, unsigned int> qp_threshold;
	unsigned int I_frame_interval = 3000;
	std::string bitrate_mode = "cbr";
	unsigned int bitrate_minmum = 0;
	unsigned int bitrate_start = 0;
	unsigned int bitrate_maxmum = 100000000;
	int playout_delay_min_ms = -1;
	int playout_delay_max_ms = -1;
};

// 采集缓冲、驱动和声学路径的固定延迟，按实测回环时间扣除播放队列后调节。
constexpr int kDefaultStreamDelayBaseMs = 60;

struct AudioProcessingConfig {
	int stream_delay_base_ms = kDefaultStreamDelayBaseMs;
	bool aec_enabled = false;
	bool aec_mobile_mode = false;
	bool noise_suppression_enabled = false;
	int noise_suppression_level = 1;  // low, moderate, high, very_high
	bool high_pass_filter_enabled = false;
	bool transient_suppression_enabled = false;
	bool voice_detection_enabled = false;
	bool agc1_enabled = false;
	int agc1_mode = 1;  // adaptive_digital, fixed_digital
	int agc1_target_level_dbfs = 3;
	int agc1_compression_gain_db = 9;
	bool agc1_limiter_enabled = true;
	bool agc2_enabled = false;
	float agc2_fixed_gain_db = 0.0f;
	bool agc2_adaptive_digital_enabled = false;
	float agc2_extra_saturation_margin_db = 2.0f;
	bool residual_echo_detector_enabled = false;
	bool level_estimation_enabled = false;
};

struct AudioNetworkConfig {
	// -1 表示未配置，沿用 WebRTC 默认行为。
	int network_adaptor = -1;
	int max_bitrate_bps = -1;
	int min_delay_ms = -1;
	int max_packets = -1;
};

struct RtcConfig {
	struct IceServer {
		std::vector<std::string> urls;
		std::string username;
		std::string password;
	};

	std::string api_server_url;
	std::string signaling_server_url;
	std::string SRS_api_server_url;
	std::vector<IceServer> ice_servers;
	std::map<std::string, std::pair<long, long>> resolution_limit;
	bool use_strategy = false;
	std::map<long, std::vector<long>> strategy;
	EncodeParamsConfig encode_params;
	bool netstats_report = false;
	bool use_codec_pool = false;
	std::vector<unsigned int> codecs;
	AudioProcessingConfig audio_processing;
	AudioNetworkConfig audio_network;

	bool use_NVENC = false;
#ifdef _WIN32
	bool use_NVDEC = true;
#else
	bool use_NVDEC = false;
#endif
	std::string jetson_h264_encoder = "jetson";

	long ping_timeout = 2000;
	long pong_timeout = 4000;  // unit: milliseconds
	long reconnect_interval = 2500;
};

struct VideoDeviceCapability {
	size_t width;
	size_t height;
	size_t max_fps;
	// TO DO
	// VideoType video_type;
};

struct VideoDevice {
	size_t device_index;
	std::string device_name;
	std::string device_uniqueid;
	std::string product_uniqueid;
	std::vector<VideoDeviceCapability> device_capabilities;
};

enum class PriorityType {
	VeryLow = 0,
	Low,
	Medium,
	High,
};

enum class RoomType {
	VideoBroadcasting = 0,  // one to many
	VideoConference,        // many to many, not implemented yet
};

struct Room {
	RoomId roomid;
	RoomType room_type;
	SessionIds sessionids;
	SessionId broadcaster_sessionid = -1;
};

enum class ErrorCode {
	OK = 0,
	InternalError,
	RoomNotExisted,
	RoomAlreadyExisted,
	AgentAlreadyInRoom,
	AgentNotLogined,
};

struct PCMData {
	size_t bits_per_sample;
	size_t sample_rate;
	size_t number_of_channels;
	size_t number_of_frames;
	void* buffer;
	size_t sz_buffer;
};

struct YUV420pFrame {
	size_t width;
	size_t height;
	size_t stride_Y;
	size_t stride_U;
	size_t stride_V;
	unsigned char* buffer;
	size_t sz_buffer;
};

VTS_RTC_NAMESPACE_END
