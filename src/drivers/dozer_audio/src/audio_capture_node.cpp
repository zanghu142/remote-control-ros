#include "audio_capture_node.h"

#include <stdexcept>

namespace dozer_audio {

AudioCaptureNode::AudioCaptureNode(const rclcpp::NodeOptions& options)
    : Node("audio_capture", options) {
  rtc_audio::AudioCaptureOptions capture_options;
  capture_options.device_name = declare_parameter<std::string>("device_name", "default");
  const auto sample_rate = declare_parameter<int64_t>("sample_rate", 48000);
  const auto channels = declare_parameter<int64_t>("channels", 1);
  if (!rtc_audio::IsSupportedPcmFormat(sample_rate, channels, sample_rate / 100)) {
    throw std::invalid_argument(std::string("Audio requires ") +
                                rtc_audio::kPcmFormatDescription);
  }
  capture_options.sample_rate = static_cast<int>(sample_rate);
  capture_options.channels = static_cast<int>(channels);
  frame_id_ = declare_parameter<std::string>("frame_id", "microphone");
  const auto topic = declare_parameter<std::string>("topic", "/audio/capture");
  publisher_ = create_publisher<dozer_msgs::msg::AudioFrame>(
      // 与订阅端一致，允许一次设备回调连续发布多个 10 ms 帧。
      topic, rclcpp::SensorDataQoS().keep_last(10));
  std::string error;
  if (!capture_.Start(capture_options, [this](const rtc_audio::AudioFrameView& frame) {
        if (!rclcpp::ok(get_node_base_interface()->get_context())) { return; }
        dozer_msgs::msg::AudioFrame message;
        message.header.stamp = now();
        message.header.frame_id = frame_id_;
        message.sample_rate = static_cast<uint32_t>(frame.sample_rate);
        message.channels = static_cast<uint16_t>(frame.number_of_channels);
        message.bits_per_sample = static_cast<uint16_t>(frame.bits_per_sample);
        message.frame_count = static_cast<uint32_t>(frame.number_of_frames);
        const auto* bytes = static_cast<const uint8_t*>(frame.data);
        message.data.assign(bytes, bytes + frame.data_size);
        publisher_->publish(message);
      }, &error)) {
    throw std::runtime_error(error);
  }
  RCLCPP_INFO(get_logger(), "Publishing %ld Hz / %ld channel PCM on %s from %s",
              sample_rate, channels, publisher_->get_topic_name(),
              capture_options.device_name.c_str());
}

AudioCaptureNode::~AudioCaptureNode() { capture_.Stop(); }

}
