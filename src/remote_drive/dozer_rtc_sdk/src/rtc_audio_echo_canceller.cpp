#include "rtc_audio_echo_canceller.h"

#include <api/audio/echo_canceller3_factory.h>
#include <modules/audio_processing/include/audio_processing.h>
#include <modules/audio_processing/include/audio_processing_statistics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <sstream>

#include "log/log_manager.h"
#include "rtc_audio/audio_device.h"

bool RtcAudioEchoCanceller::HasAnyProcessing(const vts_rtc::AudioProcessingConfig& options) {
  return options.aec_enabled || options.noise_suppression_enabled ||
         options.high_pass_filter_enabled || options.transient_suppression_enabled ||
         options.voice_detection_enabled || options.agc1_enabled ||
         options.agc2_enabled || options.residual_echo_detector_enabled ||
         options.level_estimation_enabled;
}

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
    // 工程车辆扬声器到麦克风的声学路径通常较长，扩大默认滤波器
    // 尾部以覆盖多径反射。每项长度仍受 10 ms AEC3 block 和 CPU 预算限制。
    aec3_config.filter.refined.length_blocks = 32;
    aec3_config.filter.coarse.length_blocks = 32;
    aec3_config.filter.refined_initial.length_blocks = 32;
    aec3_config.filter.coarse_initial.length_blocks = 32;
    aec3_config.suppressor.nearend_average_blocks = 2;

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
      diagnostics_enabled_ = options_.aec_enabled || options_.voice_detection_enabled ||
                             options_.residual_echo_detector_enabled ||
                             options_.level_estimation_enabled;
    }
  }

  using Clock = std::chrono::steady_clock;
  // 同一时间窗内比较播放参考、麦克风和实际送编码的电平，不保留音频内容。
  struct Level {
    size_t packets = 0;
    size_t samples = 0;
    double energy = 0;

    void Add(const int16_t* data, size_t count) {
      ++packets;
      samples += count;
      for (size_t i = 0; i < count; ++i) {
        energy += static_cast<double>(data[i]) * data[i];
      }
    }

    int Dbfs() const {
      if (energy == 0) return -100;
      return static_cast<int>(std::lround(10 * std::log10(
          energy / samples / (32768.0 * 32768.0))));
    }
  };
  Level mic_, reference_, sent_;
  struct StreamState {
    bool unsupported = false;
    Clock::time_point success{};
  };
  StreamState capture_, render_;
  Clock::time_point last_format_warning_{};
  Clock::time_point last_processing_warning_{};

  void WarnProcessingFailure(const char* direction, int result, size_t rate,
                             size_t channels) {
    const auto now = Clock::now();
    if (now - last_processing_warning_ >= std::chrono::seconds(1)) {
      last_processing_warning_ = now;
      LOG_WARN("APM %s failed: code=%d rate=%zu channels=%zu",
               direction, result, rate, channels);
    }
  }

  bool CheckFormat(StreamState& state, size_t rate, size_t channels, size_t frames) {
    state.success = {};
    state.unsupported = !rtc_audio::IsSupportedPcmFormat(rate, channels, frames);
    const auto now = Clock::now();
    if (state.unsupported && now - last_format_warning_ >= std::chrono::seconds(1)) {
      last_format_warning_ = now;
      LOG_WARN("APM skipped %zu Hz, %zu channels, %zu frames; expected %s",
               rate, channels, frames, rtc_audio::kPcmFormatDescription);
    }
    return !state.unsupported;
  }

  mutable std::mutex mutex_;
  vts_rtc::AudioProcessingConfig options_;
  rtc::scoped_refptr<webrtc::AudioProcessing> apm_;
  bool initialized_ = false;
  bool enabled_ = false;
  bool diagnostics_enabled_ = false;
  Clock::time_point last_diagnostics_time_ = Clock::now();
  std::chrono::steady_clock::time_point last_delay_warning_{};
  int last_stream_delay_ms_ = options_.stream_delay_base_ms;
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
  impl_->enabled_ = enabled && impl_->initialized_ && HasAnyProcessing(impl_->options_);
  impl_->capture_ = {};
  impl_->render_ = {};
  impl_->mic_ = {};
  impl_->reference_ = {};
  impl_->sent_ = {};
  impl_->last_diagnostics_time_ = Impl::Clock::now();
  return !enabled || impl_->enabled_;
}

RtcAudioEchoCanceller::Status RtcAudioEchoCanceller::status() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->initialized_) return Status::Uninitialized;
  if (!impl_->enabled_) return Status::Disabled;
  if (impl_->capture_.unsupported || impl_->render_.unsupported)
    return Status::UnsupportedFormat;
  const auto cutoff = Impl::Clock::now() - std::chrono::seconds(1);
  if (impl_->capture_.success <= cutoff ||
      (impl_->options_.aec_enabled && impl_->render_.success <= cutoff))
    return Status::Waiting;
  return Status::Active;
}

bool RtcAudioEchoCanceller::enabled() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->enabled_;
}

bool RtcAudioEchoCanceller::echo_cancellation_enabled() const {
  // 配置在构造后不变，状态查询统一检查最近一秒的双向处理结果。
  return impl_->options_.aec_enabled && status() == Status::Active;
}

bool RtcAudioEchoCanceller::ProcessRenderFrame(const void* pcm,
                                              size_t sample_rate,
                                              size_t channels,
                                              size_t frames,
                                              size_t queued_playback_ms) {
  if (pcm == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->enabled_ || !impl_->options_.aec_enabled ||
      !impl_->CheckFormat(impl_->render_, sample_rate, channels, frames)) {
    return false;
  }
  impl_->queued_playback_ms_ = std::min<size_t>(queued_playback_ms, 300);

  const webrtc::StreamConfig stream(static_cast<int>(sample_rate), channels);
  impl_->render_output_.resize(frames * channels);
  const int result = impl_->apm_->ProcessReverseStream(
      static_cast<const int16_t*>(pcm), stream, stream,
      impl_->render_output_.data());
  if (result != 0) {
    impl_->WarnProcessingFailure("render", result, sample_rate, channels);
    return false;
  }
  impl_->render_.success = Impl::Clock::now();
  impl_->reference_.Add(static_cast<const int16_t*>(pcm), frames * channels);
  return true;
}

bool RtcAudioEchoCanceller::ProcessCaptureFrame(
    const int16_t* pcm,
    size_t sample_rate,
    size_t channels,
    size_t frames,
    std::vector<int16_t>* processed) {
  if (pcm == nullptr || processed == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->enabled_ ||
      !impl_->CheckFormat(impl_->capture_, sample_rate, channels, frames)) {
    return false;
  }

  const size_t sample_count = frames * channels;
  processed->resize(sample_count);
  const webrtc::StreamConfig stream(static_cast<int>(sample_rate), channels);
  const int stream_delay_ms = static_cast<int>(std::min<size_t>(
      static_cast<size_t>(impl_->options_.stream_delay_base_ms) +
          impl_->queued_playback_ms_, 300));
  if (impl_->apm_->set_stream_delay_ms(stream_delay_ms) == 0) {
    impl_->last_stream_delay_ms_ = stream_delay_ms;
  } else {
    // 延迟只是提示，恢复上次有效值，首次失败时回退到配置基准。
    const int retry = impl_->apm_->set_stream_delay_ms(impl_->last_stream_delay_ms_);
    const auto now = Impl::Clock::now();
    if (now - impl_->last_delay_warning_ >= std::chrono::seconds(1)) {
      impl_->last_delay_warning_ = now;
      LOG_WARN("APM delay %d ms rejected, fallback %d ms result=%d",
               stream_delay_ms, impl_->last_stream_delay_ms_, retry);
    }
  }
  const int result = impl_->apm_->ProcessStream(pcm, stream, stream, processed->data());
  if (result != 0) {
    impl_->WarnProcessingFailure("capture (PCM bypass)", result, sample_rate, channels);
    processed->clear();
    return false;
  }
  const auto now = std::chrono::steady_clock::now();
  impl_->capture_.success = now;
  if (impl_->options_.aec_enabled) {
    impl_->mic_.Add(pcm, sample_count);
    impl_->sent_.Add(processed->data(), sample_count);
  }
  if (impl_->diagnostics_enabled_ &&
      now - impl_->last_diagnostics_time_ >= std::chrono::seconds(1)) {
    const auto stats = impl_->apm_->GetStatistics();
    std::ostringstream summary;
    if (impl_->options_.aec_enabled) {
      summary << " window_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                     now - impl_->last_diagnostics_time_).count()
              << " capture_frames=" << impl_->mic_.packets
              << " render_frames=" << impl_->reference_.packets
              << " render_dbfs=" << impl_->reference_.Dbfs()
              << " mic_dbfs=" << impl_->mic_.Dbfs()
              << " processed_dbfs=" << impl_->sent_.Dbfs()
              << " delay_hint_ms=" << impl_->last_stream_delay_ms_;
      impl_->mic_ = {};
      impl_->reference_ = {};
      impl_->sent_ = {};
    }
    impl_->last_diagnostics_time_ = now;
    const auto append = [&summary](const char* name, const auto& value) {
      if (value.has_value()) summary << " " << name << "=" << *value;
    };
    append("output_rms_dbfs", stats.output_rms_dbfs);
    append("voice_detected", stats.voice_detected);
    append("residual_echo_likelihood", stats.residual_echo_likelihood);
    append("delay_ms", stats.delay_ms);
    append("delay_median_ms", stats.delay_median_ms);
    append("delay_standard_deviation_ms", stats.delay_standard_deviation_ms);
    append("echo_return_loss", stats.echo_return_loss);
    append("echo_return_loss_enhancement", stats.echo_return_loss_enhancement);
    append("divergent_filter_fraction", stats.divergent_filter_fraction);
    append("residual_echo_likelihood_recent_max", stats.residual_echo_likelihood_recent_max);
    if (summary.tellp() > 0) {
      LOG_INFO("[AudioProcessing]%s", summary.str().c_str());
    }
  }
  return true;
}
