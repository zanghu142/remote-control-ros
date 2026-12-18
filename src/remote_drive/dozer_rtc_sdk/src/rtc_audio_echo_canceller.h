#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include "rtc_types.h"

class RtcAudioEchoCanceller {
 public:
  explicit RtcAudioEchoCanceller(
      const vts_rtc::AudioProcessingConfig& config = {});
  ~RtcAudioEchoCanceller();

  RtcAudioEchoCanceller(const RtcAudioEchoCanceller&) = delete;
  RtcAudioEchoCanceller& operator=(const RtcAudioEchoCanceller&) = delete;

  enum class Status { Uninitialized, Disabled, Waiting, UnsupportedFormat, Active };
  static bool HasAnyProcessing(const vts_rtc::AudioProcessingConfig& options);
  Status status() const;
  bool initialized() const;
  bool SetEnabled(bool enabled);
  bool enabled() const;
  bool echo_cancellation_enabled() const;

  bool ProcessRenderFrame(const void* pcm,
                          size_t sample_rate,
                          size_t channels,
                          size_t frames,
                          size_t queued_playback_ms);
  bool ProcessCaptureFrame(const int16_t* pcm,
                           size_t sample_rate,
                           size_t channels,
                           size_t frames,
                           std::vector<int16_t>* processed);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};
