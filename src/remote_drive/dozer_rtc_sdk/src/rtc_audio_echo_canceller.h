#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class RtcAudioEchoCanceller {
 public:
  RtcAudioEchoCanceller();
  ~RtcAudioEchoCanceller();

  RtcAudioEchoCanceller(const RtcAudioEchoCanceller&) = delete;
  RtcAudioEchoCanceller& operator=(const RtcAudioEchoCanceller&) = delete;

  bool initialized() const;
  bool SetEnabled(bool enabled);
  bool enabled() const;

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
