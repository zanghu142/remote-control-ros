#include <absl/strings/match.h>
#include <modules/video_coding/codecs/h264/include/h264.h>

#include "log/log_manager.h"
#include "rtc_base/logging.h"
#include "rtc_encoder_factory.h"

#ifndef USE_DEFAULT_JETSON_ENCODER
#if defined(VTSRTC_JETSON_ENCODER_AVAILABLE)
#include "nvidia-jetson/jetsonh264_encoder_impl.h"
#endif
#ifdef VTSRTC_HAS_GSTREAMER
#include "rasp/rasp_h264_encoder_impl.h"
#endif
#endif

namespace webrtc {

std::vector<SdpVideoFormat> RtcEncoderFactory::GetSupportedFormats() const {
  // return webrtc::SupportedH264Codecs();

  return {
      // 双目原生 1920x1200 超过 Level 4.2 的 MaxFS，优先协商 Level 5.1。
      CreateH264Format(H264::kProfileBaseline, H264::kLevel5_1, "1"),
      CreateH264Format(H264::kProfileBaseline, H264::kLevel5_1, "0"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel5_1,
                       "1"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel5_1,
                       "0"),
      CreateH264Format(H264::kProfileBaseline, H264::kLevel4, "1"),
      CreateH264Format(H264::kProfileBaseline, H264::kLevel4, "0"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel4, "1"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel4, "0"),
      CreateH264Format(H264::kProfileBaseline, H264::kLevel3_1, "1"),
      CreateH264Format(H264::kProfileBaseline, H264::kLevel3_1, "0"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel3_1, "1"),
      CreateH264Format(H264::kProfileConstrainedBaseline, H264::kLevel3_1, "0"),
      CreateH264Format(H264::kProfileHigh, H264::kLevel5_1, "1"),
      CreateH264Format(H264::kProfileHigh, H264::kLevel5_1, "0")};
}

VideoEncoderFactory::CodecInfo RtcEncoderFactory::QueryVideoEncoder(
    const SdpVideoFormat& format) const {
  CodecInfo info;
  info.has_internal_source = false;
  info.is_hardware_accelerated = true;

  return info;
}

std::unique_ptr<VideoEncoder> RtcEncoderFactory::CreateVideoEncoder(
    const SdpVideoFormat& format) {
  if (absl::EqualsIgnoreCase(format.name, cricket::kH264CodecName)) {
#ifdef USE_DEFAULT_JETSON_ENCODER
    LOG_ERROR("[WEBRTC] RtcEncoderFactory should not be used when "
              "USE_DEFAULT_JETSON_ENCODER is enabled");
    return nullptr;
#else
    const bool use_rasp =
        absl::EqualsIgnoreCase(rtc_config_.jetson_h264_encoder, "rasp");
    const bool use_jetson =
        absl::EqualsIgnoreCase(rtc_config_.jetson_h264_encoder, "jetson");

    if (use_rasp) {
#ifdef VTSRTC_HAS_GSTREAMER
      LOG_INFO(
          "[WEBRTC] Select runtime H264 encoder: "
          "rasp-gstreamer-v4l2");
      return std::make_unique<RaspH264EncoderImpl>(cricket::VideoCodec(format),
                                                   rtc_config_);
#else
      LOG_WARN(
          "[WEBRTC] Raspberry Pi encoder requested but GStreamer support is "
          "not built in, fallback to jetson");
#endif
    }

#if defined(VTSRTC_JETSON_ENCODER_AVAILABLE)
    if (use_jetson) {
      LOG_INFO("[WEBRTC] Select runtime Jetson H264 encoder: jetson");
      return std::make_unique<JetsonH264EncoderImpl>(
          cricket::VideoCodec(format), rtc_config_);
    }

    if (!use_rasp) {
      LOG_WARN(
          "[WEBRTC] Unknown jetson_h264_encoder value: %s, supported values "
          "are jetson/rasp. Fallback to jetson",
          rtc_config_.jetson_h264_encoder.c_str());
    }

    LOG_INFO("[WEBRTC] Select runtime Jetson H264 encoder: jetson");
    return std::make_unique<JetsonH264EncoderImpl>(
        cricket::VideoCodec(format), rtc_config_);
#else
    // 本构建未包含 Jetson NVENC：所有选择都落到 GStreamer 编码后端。
    if (!use_rasp) {
      LOG_WARN(
          "[WEBRTC] jetson_h264_encoder=%s is unavailable because the Jetson "
          "NVENC encoder is not built, fallback to GStreamer encoder",
          rtc_config_.jetson_h264_encoder.c_str());
    }
#ifdef VTSRTC_HAS_GSTREAMER
    LOG_INFO("[WEBRTC] Select runtime H264 encoder: rasp-gstreamer-v4l2");
    return std::make_unique<RaspH264EncoderImpl>(cricket::VideoCodec(format),
                                                 rtc_config_);
#else
    LOG_ERROR(
        "[WEBRTC] No H.264 encoder backend is available in this build: build "
        "with GStreamer or enable the Jetson NVENC encoder");
    return nullptr;
#endif
#endif
#endif

  }

  LOG_ERROR("[WEBRTC] Trying to created encoder of unsupported format %s",
            format.name.c_str());
  return nullptr;
}

}  // namespace webrtc
