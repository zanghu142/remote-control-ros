#include "rtc_audio_echo_canceller.h"

#include <api/audio/echo_canceller3_factory.h>
#include <modules/audio_processing/include/audio_processing.h>

#include <algorithm>
#include <mutex>

class RtcAudioEchoCanceller::Impl {
 public:
  Impl() {
    webrtc::AudioProcessing::Config config;
    config.pipeline.maximum_internal_processing_rate = 48000;
    config.pipeline.multi_channel_render = true;
    config.echo_canceller.enabled = true;
    config.echo_canceller.mobile_mode = false;
    webrtc::EchoCanceller3Config aec3_config;
    aec3_config.echo_removal_control.has_clock_drift = true;

    webrtc::AudioProcessingBuilder builder;
    apm_ = rtc::scoped_refptr<webrtc::AudioProcessing>(
        builder
            .SetEchoControlFactory(
                std::make_unique<webrtc::EchoCanceller3Factory>(aec3_config))
            .Create());
    if (apm_) {
      apm_->ApplyConfig(config);
      initialized_ = apm_->Initialize() == 0;
      enabled_ = initialized_;
    }
  }

  static bool IsSupported(size_t sample_rate,
                          size_t channels,
                          size_t frames) {
    return (sample_rate == 8000 || sample_rate == 16000 ||
            sample_rate == 32000 || sample_rate == 48000) &&
           (channels == 1 || channels == 2) &&
           frames == sample_rate / 100;
  }

  mutable std::mutex mutex_;
  rtc::scoped_refptr<webrtc::AudioProcessing> apm_;
  bool initialized_ = false;
  bool enabled_ = false;
  std::vector<int16_t> render_output_;
  size_t queued_playback_ms_ = 0;
};

RtcAudioEchoCanceller::RtcAudioEchoCanceller()
    : impl_(std::make_unique<Impl>()) {}

RtcAudioEchoCanceller::~RtcAudioEchoCanceller() = default;

bool RtcAudioEchoCanceller::initialized() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->initialized_;
}

bool RtcAudioEchoCanceller::SetEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  impl_->enabled_ = enabled && impl_->initialized_;
  return !enabled || impl_->enabled_;
}

bool RtcAudioEchoCanceller::enabled() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->enabled_;
}

bool RtcAudioEchoCanceller::ProcessRenderFrame(const void* pcm,
                                              size_t sample_rate,
                                              size_t channels,
                                              size_t frames,
                                              size_t queued_playback_ms) {
  if (pcm == nullptr || !Impl::IsSupported(sample_rate, channels, frames)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->enabled_) {
    return false;
  }
  impl_->queued_playback_ms_ = std::min<size_t>(queued_playback_ms, 200);

  const webrtc::StreamConfig stream(static_cast<int>(sample_rate), channels);
  impl_->render_output_.resize(frames * channels);
  const int result = impl_->apm_->ProcessReverseStream(
      static_cast<const int16_t*>(pcm), stream, stream,
      impl_->render_output_.data());
  return result == 0;
}

bool RtcAudioEchoCanceller::ProcessCaptureFrame(
    const int16_t* pcm,
    size_t sample_rate,
    size_t channels,
    size_t frames,
    std::vector<int16_t>* processed) {
  if (pcm == nullptr || processed == nullptr ||
      !Impl::IsSupported(sample_rate, channels, frames)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->enabled_) {
    return false;
  }

  const size_t sample_count = frames * channels;
  processed->resize(sample_count);
  const webrtc::StreamConfig stream(static_cast<int>(sample_rate), channels);
  const int stream_delay_ms = static_cast<int>(std::min<size_t>(
      60 + impl_->queued_playback_ms_, 300));
  if (impl_->apm_->set_stream_delay_ms(stream_delay_ms) != 0 ||
      impl_->apm_->ProcessStream(pcm, stream, stream, processed->data()) != 0) {
    processed->clear();
    return false;
  }
  return true;
}
