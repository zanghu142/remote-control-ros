#include "rtc_audio_echo_canceller.h"

#include <api/audio/echo_canceller3_factory.h>
#include <modules/audio_processing/include/audio_processing.h>
#include <modules/audio_processing/include/audio_processing_statistics.h>

#include <algorithm>
#include <chrono>
#include <mutex>

#include "log/log_manager.h"

class RtcAudioEchoCanceller::Impl {
 public:
  explicit Impl(const vts_rtc::AudioProcessingConfig& options)
      : options_(options) {
    webrtc::AudioProcessing::Config config;
    config.pipeline.maximum_internal_processing_rate = 48000;
    config.pipeline.multi_channel_render = true;
    config.echo_canceller.enabled = options_.aec_enabled;
    config.echo_canceller.mobile_mode = options_.aec_mobile_mode;
    config.noise_suppression.enabled = options_.noise_suppression_enabled;
    config.noise_suppression.level = static_cast<
        webrtc::AudioProcessing::Config::NoiseSuppression::Level>(
            options_.noise_suppression_level);
    config.high_pass_filter.enabled = options_.high_pass_filter_enabled;
    config.transient_suppression.enabled = options_.transient_suppression_enabled;
    config.voice_detection.enabled = options_.voice_detection_enabled;
    config.gain_controller1.enabled = options_.agc1_enabled;
    config.gain_controller1.mode = static_cast<
        webrtc::AudioProcessing::Config::GainController1::Mode>(options_.agc1_mode);
    config.gain_controller1.target_level_dbfs = options_.agc1_target_level_dbfs;
    config.gain_controller1.compression_gain_db = options_.agc1_compression_gain_db;
    config.gain_controller1.enable_limiter = options_.agc1_limiter_enabled;
    config.gain_controller2.enabled = options_.agc2_enabled;
    config.gain_controller2.fixed_digital.gain_db = options_.agc2_fixed_gain_db;
    config.gain_controller2.adaptive_digital.enabled =
        options_.agc2_adaptive_digital_enabled;
    config.gain_controller2.adaptive_digital.extra_saturation_margin_db =
        options_.agc2_extra_saturation_margin_db;
    config.residual_echo_detector.enabled =
        options_.residual_echo_detector_enabled;
    config.level_estimation.enabled = options_.level_estimation_enabled;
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
      enabled_ = initialized_ && HasAnyProcessing(options_);
      diagnostics_enabled_ = options_.voice_detection_enabled ||
                             options_.residual_echo_detector_enabled ||
                             options_.level_estimation_enabled;
    }
  }

  static bool HasAnyProcessing(const vts_rtc::AudioProcessingConfig& options) {
    return options.aec_enabled || options.noise_suppression_enabled ||
           options.high_pass_filter_enabled || options.transient_suppression_enabled ||
           options.voice_detection_enabled || options.agc1_enabled ||
           options.agc2_enabled || options.residual_echo_detector_enabled ||
           options.level_estimation_enabled;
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
  vts_rtc::AudioProcessingConfig options_;
  rtc::scoped_refptr<webrtc::AudioProcessing> apm_;
  bool initialized_ = false;
  bool enabled_ = false;
  bool diagnostics_enabled_ = false;
  std::chrono::steady_clock::time_point last_diagnostics_time_{};
  std::vector<int16_t> render_output_;
  size_t queued_playback_ms_ = 0;
};

RtcAudioEchoCanceller::RtcAudioEchoCanceller(
    const vts_rtc::AudioProcessingConfig& config)
    : impl_(std::make_unique<Impl>(config)) {}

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

bool RtcAudioEchoCanceller::echo_cancellation_enabled() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->enabled_ && impl_->options_.aec_enabled;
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
  if (!impl_->enabled_ || !impl_->options_.aec_enabled) {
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
  const auto now = std::chrono::steady_clock::now();
  if (impl_->diagnostics_enabled_ &&
      now - impl_->last_diagnostics_time_ >= std::chrono::seconds(1)) {
    impl_->last_diagnostics_time_ = now;
    const auto stats = impl_->apm_->GetStatistics();
    const int rms_dbfs = stats.output_rms_dbfs.has_value()
                             ? *stats.output_rms_dbfs
                             : -127;
    const int voice_detected = stats.voice_detected.has_value()
                                   ? (*stats.voice_detected ? 1 : 0)
                                   : -1;
    const double residual_echo = stats.residual_echo_likelihood.has_value()
                                     ? *stats.residual_echo_likelihood
                                     : -1.0;
    LOG_INFO("[AudioProcessing] output_rms_dbfs=%d voice_detected=%d residual_echo_likelihood=%.3f",
             rms_dbfs, voice_detected, residual_echo);
  }
  return true;
}
