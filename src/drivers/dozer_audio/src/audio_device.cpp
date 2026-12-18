#include "rtc_audio/audio_device.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <thread>

namespace rtc_audio {
namespace {

// 设备可能一次提交多个 10 ms 帧，保留完整设备块和一帧调度余量。
constexpr size_t kMaxCaptureQueuedMs = 100;
// 60 ms 兼顾对讲延迟和短时抖动容忍度。
constexpr size_t kMaxPlaybackQueuedMs = 60;
constexpr size_t kHardPlaybackQueuedMs = 300;

bool InitializeAudioSubsystem(std::string* error_message) {
  if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    return true;
  }
  if (error_message != nullptr) {
    *error_message = std::string("SDL audio initialization failed: ") +
                     SDL_GetError();
  }
  return false;
}

bool EnumerateDevices(bool capture,
                      std::vector<AudioDeviceInfo>* devices,
                      std::string* error_message) {
  if (devices == nullptr) {
    if (error_message != nullptr) {
      *error_message = "Audio device output list must not be null";
    }
    return false;
  }
  devices->clear();
  if (!InitializeAudioSubsystem(error_message)) {
    return false;
  }

  int count = 0;
  SDL_AudioDeviceID* device_ids =
      capture ? SDL_GetAudioRecordingDevices(&count)
              : SDL_GetAudioPlaybackDevices(&count);
  if (device_ids == nullptr) {
    if (error_message != nullptr) {
      *error_message = std::string("Audio device enumeration failed: ") +
                       SDL_GetError();
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return false;
  }

  devices->reserve(static_cast<size_t>(std::max(count, 0)));
  for (int i = 0; i < count; ++i) {
    const char* name = SDL_GetAudioDeviceName(device_ids[i]);
    AudioDeviceInfo device;
    device.id = static_cast<uint32_t>(device_ids[i]);
    device.name = name != nullptr ? name : "(unknown)";
    devices->push_back(device);
  }
  SDL_free(device_ids);
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
  return true;
}

SDL_AudioFormat BitsToSdlFormat(size_t bits_per_sample) {
  switch (bits_per_sample) {
    case 8:
      return SDL_AUDIO_S8;
    case 16:
      return SDL_AUDIO_S16;
    case 32:
      return SDL_AUDIO_S32;
    default:
      return SDL_AUDIO_UNKNOWN;
  }
}

bool ResolveConfiguredDevice(bool capture,
                             const std::string& configured_name,
                             SDL_AudioDeviceID* sdl_device_id,
                             std::string* error_message) {
  if (sdl_device_id == nullptr) {
    return false;
  }
  if (configured_name.empty() || configured_name == "default") {
    *sdl_device_id = capture ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING
                             : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    return true;
  }

  std::vector<AudioDeviceInfo> devices;
  if (!EnumerateDevices(capture, &devices, error_message)) {
    return false;
  }
  uint32_t resolved_id = kSystemDefaultDeviceId;
  if (!ResolveAudioDeviceName(devices, configured_name, &resolved_id,
                              error_message)) {
    return false;
  }
  *sdl_device_id = static_cast<SDL_AudioDeviceID>(resolved_id);
  return true;
}

size_t CaptureQueuePackets(SDL_AudioStream* stream) {
  SDL_AudioSpec spec{};
  int frames = 0;
  const auto device = SDL_GetAudioStreamDevice(stream);
  if (!device || !SDL_GetAudioDeviceFormat(device, &spec, &frames) ||
      spec.freq <= 0 || frames <= 0) {
    return 6;  // 无法获取设备周期时允许 60 ms 短时积压。
  }
  const size_t period = static_cast<size_t>(spec.freq) * kPcmFrameMs;
  const size_t packets = (static_cast<size_t>(frames) * 1000 + period - 1) / period;
  return std::min(packets + 1, kMaxCaptureQueuedMs / kPcmFrameMs);
}

bool DiscardAudioStreamData(SDL_AudioStream* stream,
                            size_t bytes_to_discard,
                            std::vector<char>* scratch_buffer) {
  if (stream == nullptr || scratch_buffer == nullptr ||
      scratch_buffer->empty()) {
    return false;
  }

  while (bytes_to_discard > 0) {
    const int discard_size = static_cast<int>(std::min(
        bytes_to_discard, scratch_buffer->size()));
    const int discarded = SDL_GetAudioStreamData(
        stream, scratch_buffer->data(), discard_size);
    if (discarded <= 0) {
      return false;
    }
    bytes_to_discard -= static_cast<size_t>(discarded);
  }
  return true;
}

}  // 匿名命名空间

bool EnumerateCaptureDevices(std::vector<AudioDeviceInfo>* devices,
                             std::string* error_message) {
  return EnumerateDevices(true, devices, error_message);
}

bool EnumeratePlaybackDevices(std::vector<AudioDeviceInfo>* devices,
                              std::string* error_message) {
  return EnumerateDevices(false, devices, error_message);
}

bool ResolveAudioDeviceName(const std::vector<AudioDeviceInfo>& devices,
                            const std::string& configured_name,
                            uint32_t* device_id,
                            std::string* error_message) {
  if (device_id == nullptr) {
    if (error_message != nullptr) {
      *error_message = "Audio device ID output must not be null";
    }
    return false;
  }
  if (configured_name.empty() || configured_name == "default") {
    *device_id = kSystemDefaultDeviceId;
    return true;
  }
  for (const AudioDeviceInfo& device : devices) {
    if (device.name == configured_name) {
      *device_id = device.id;
      return true;
    }
  }
  if (error_message != nullptr) {
    *error_message = std::string("Audio device not found: ") + configured_name;
    if (!devices.empty()) {
      *error_message += "; available devices:";
      for (const AudioDeviceInfo& device : devices) {
        *error_message += std::string(" [") + device.name + "]";
      }
    }
  }
  return false;
}

class AudioCapture::Impl {
 public:
  ~Impl() { Stop(); }

  bool Start(const AudioCaptureOptions& options,
             const AudioFrameCallback& callback,
             std::string* error_message) {
    Stop();
    if (!callback) {
      if (error_message != nullptr) {
        *error_message = "Audio capture callback must not be empty";
      }
      return false;
    }
    if (options.frame_duration_ms != kPcmFrameMs ||
        !IsSupportedPcmFormat(options.sample_rate, options.channels,
                              options.sample_rate / 100)) {
      if (error_message != nullptr) {
        *error_message = std::string("Invalid audio capture format: ") +
                         kPcmFormatDescription;
      }
      return false;
    }
    if (!InitializeAudioSubsystem(error_message)) {
      return false;
    }
    audio_initialized_ = true;

    SDL_AudioSpec spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.format = SDL_AUDIO_S16;
    spec.channels = options.channels;
    spec.freq = options.sample_rate;
    SDL_AudioDeviceID device_id = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
    if (!ResolveConfiguredDevice(true, options.device_name, &device_id,
                                 error_message)) {
      Stop();
      return false;
    }
    stream_ =
        SDL_OpenAudioDeviceStream(device_id, &spec, nullptr, nullptr);
    if (stream_ == nullptr) {
      if (error_message != nullptr) {
        *error_message = std::string("Audio capture open failed: ") +
                         SDL_GetError();
      }
      Stop();
      return false;
    }
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
      if (error_message != nullptr) {
        *error_message = std::string("Audio capture start failed: ") +
                         SDL_GetError();
      }
      Stop();
      return false;
    }

    options_ = options;
    callback_ = callback;
    stop_requested_.store(false);
    running_.store(true);
    try {
      worker_ = std::thread([this]() { CaptureLoop(); });
    } catch (const std::exception& ex) {
      if (error_message != nullptr) {
        *error_message = std::string("Audio capture worker failed: ") +
                         ex.what();
      }
      Stop();
      return false;
    }
    return true;
  }

  void Stop() {
    stop_requested_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
    running_.store(false);
    callback_ = AudioFrameCallback();
    if (stream_ != nullptr) {
      SDL_DestroyAudioStream(stream_);
      stream_ = nullptr;
    }
    if (audio_initialized_) {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      audio_initialized_ = false;
    }
  }

  bool running() const { return running_.load(); }

 private:
  void CaptureLoop() {
    const size_t frames_per_packet =
        static_cast<size_t>(options_.sample_rate) *
        static_cast<size_t>(options_.frame_duration_ms) / 1000;
    const size_t packet_bytes = frames_per_packet *
                                static_cast<size_t>(options_.channels) *
                                sizeof(int16_t);
    std::vector<char> pending;
    pending.reserve(packet_bytes * 4);
    std::vector<char> read_buffer(packet_bytes * 4);
    size_t consumed = 0;
    const size_t max_buffered_packets = CaptureQueuePackets(stream_);
    const size_t max_buffered_bytes =
        packet_bytes * max_buffered_packets;

    while (!stop_requested_.load()) {
      int available = SDL_GetAudioStreamAvailable(stream_);
      if (available <= 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        continue;
      }

      bool discard_failed = false;
      while (static_cast<size_t>(available) > max_buffered_bytes) {
        // 只丢弃超过上限的最旧采样，保留队尾的最新音频继续组帧。
        pending.clear();
        consumed = 0;
        const size_t bytes_to_discard =
            static_cast<size_t>(available) - max_buffered_bytes;
        if (!DiscardAudioStreamData(stream_, bytes_to_discard,
                                    &read_buffer)) {
          SDL_ClearAudioStream(stream_);
          discard_failed = true;
          break;
        }
        available = SDL_GetAudioStreamAvailable(stream_);
        if (available <= 0) {
          break;
        }
      }
      if (discard_failed || available <= 0) {
        continue;
      }
      const int read_capacity = static_cast<int>(std::min<size_t>(
          read_buffer.size(), static_cast<size_t>(available)));
      const int read_size =
          SDL_GetAudioStreamData(stream_, read_buffer.data(), read_capacity);
      if (read_size <= 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      pending.insert(pending.end(), read_buffer.data(),
                     read_buffer.data() + read_size);

      const size_t pending_packets =
          (pending.size() - consumed) / packet_bytes;
      if (pending_packets > max_buffered_packets) {
        consumed +=
            (pending_packets - max_buffered_packets) * packet_bytes;
      }

      while (pending.size() - consumed >= packet_bytes) {
        if (stop_requested_.load()) {
          break;
        }
        AudioFrameView frame;
        frame.bits_per_sample = 16;
        frame.sample_rate = static_cast<size_t>(options_.sample_rate);
        frame.number_of_channels = static_cast<size_t>(options_.channels);
        frame.number_of_frames = frames_per_packet;
        frame.data = pending.data() + consumed;
        frame.data_size = packet_bytes;
        callback_(frame);
        consumed += packet_bytes;
      }
      if (consumed > 0 &&
          (consumed == pending.size() || consumed >= packet_bytes * 4)) {
        pending.erase(pending.begin(), pending.begin() + consumed);
        consumed = 0;
      }
    }
  }

  AudioCaptureOptions options_;
  AudioFrameCallback callback_;
  SDL_AudioStream* stream_ = nullptr;
  std::thread worker_;
  std::atomic<bool> stop_requested_{true};
  std::atomic<bool> running_{false};
  bool audio_initialized_ = false;
};

class AudioPlayback::Impl {
 public:
  ~Impl() { Stop(); }

  bool Start(const AudioPlaybackOptions& options,
             std::string* error_message) {
    Stop();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!InitializeAudioSubsystem(error_message)) {
      return false;
    }
    audio_initialized_ = true;
    options_ = options;
    SDL_AudioSpec spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.format = SDL_AUDIO_S16;
    spec.channels = 1;
    spec.freq = 48000;
    SDL_AudioDeviceID device_id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (!ResolveConfiguredDevice(false, options_.device_name, &device_id,
                                 error_message)) {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      audio_initialized_ = false;
      return false;
    }
    stream_ =
        SDL_OpenAudioDeviceStream(device_id, &spec, nullptr, nullptr);
    if (stream_ == nullptr || !SDL_ResumeAudioStreamDevice(stream_)) {
      if (error_message != nullptr) {
        *error_message = std::string("Audio playback open failed: ") +
                         SDL_GetError();
      }
      CloseStream();
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      audio_initialized_ = false;
      return false;
    }
    format_ = spec.format;
    sample_rate_ = static_cast<size_t>(spec.freq);
    channels_ = static_cast<size_t>(spec.channels);
    running_.store(true);
    return true;
  }

  bool PushFrame(const AudioFrameView& frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_.load() || !frame.data ||
        !IsSupportedPcmFormat(frame.sample_rate, frame.number_of_channels,
                              frame.number_of_frames, frame.bits_per_sample) ||
        frame.data_size != frame.number_of_frames * frame.number_of_channels *
                               sizeof(int16_t) ||
        !EnsureStream(frame) || !SDL_LockAudioStream(stream_)) {
      ++stats_.failed_pushes;
      return false;
    }
    // 同一把 SDL 流锁保护检查、丢旧和入队，避免设备在中途消费。
    std::unique_ptr<SDL_AudioStream, decltype(&SDL_UnlockAudioStream)>
        unlock(stream_, SDL_UnlockAudioStream);
    const size_t bytes_per_second =
        sizeof(int16_t) * frame.number_of_channels * frame.sample_rate;
    const size_t max_queued_bytes =
        bytes_per_second * kMaxPlaybackQueuedMs / 1000;
    const size_t hard_limit_bytes =
        bytes_per_second * kHardPlaybackQueuedMs / 1000;
    int queued = SDL_GetAudioStreamQueued(stream_);
    if (queued > static_cast<int>(hard_limit_bytes)) {
      if (!SDL_ClearAudioStream(stream_)) {
        ++stats_.failed_pushes;
        return false;
      }
      ++stats_.hard_clears;
      queued = 0;
    }
    while (queued >= 0 && static_cast<size_t>(queued) + frame.data_size >
                              max_queued_bytes) {
      // Queued 是输入字节，GetData 却按设备输出格式读取，重采样时也只丢 10 ms。
      SDL_AudioSpec output{};
      if (!SDL_GetAudioStreamFormat(stream_, nullptr, &output) || output.freq <= 0) {
        ++stats_.failed_pushes;
        return false;
      }
      const int bytes = output.freq * kPcmFrameMs / 1000 * SDL_AUDIO_FRAMESIZE(output);
      discard_buffer_.resize(bytes);
      if (bytes == 0 || SDL_GetAudioStreamData(stream_, discard_buffer_.data(),
                                               bytes) != bytes) {
        ++stats_.failed_pushes;
        return false;
      }
      ++stats_.dropped_old_frames;
      const int remaining = SDL_GetAudioStreamQueued(stream_);
      if (remaining >= queued) {
        ++stats_.failed_pushes;
        return false;
      }
      queued = remaining;
    }
    if (queued < 0 || !SDL_PutAudioStreamData(stream_, frame.data,
                                static_cast<int>(frame.data_size))) {
      ++stats_.failed_pushes;
      return false;
    }
    ++stats_.pushed_frames;
    return true;
  }

  size_t queued_duration_ms() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stream_ == nullptr || sample_rate_ == 0 || channels_ == 0) {
      return 0;
    }
    const int queued_bytes = SDL_GetAudioStreamQueued(stream_);
    const size_t bytes_per_second =
        sample_rate_ * channels_ * SDL_AUDIO_BYTESIZE(format_);
    if (bytes_per_second == 0) {
      return 0;
    }
    // 估算最近一次入队帧首样本出声时间，扣掉该帧本身，最低为零。
    const size_t frame_bytes = bytes_per_second * kPcmFrameMs / 1000;
    size_t queued_ms = queued_bytes > static_cast<int>(frame_bytes)
                           ? (queued_bytes - frame_bytes) * 1000 / bytes_per_second
                           : 0;

    SDL_AudioSpec device_format;
    int device_buffer_frames = 0;
    const SDL_AudioDeviceID device_id = SDL_GetAudioStreamDevice(stream_);
    if (device_id != 0 &&
        SDL_GetAudioDeviceFormat(device_id, &device_format,
                                 &device_buffer_frames) &&
        device_format.freq > 0 && device_buffer_frames > 0) {
      queued_ms += static_cast<size_t>(device_buffer_frames) * 1000 /
                   static_cast<size_t>(device_format.freq);
    }
    // SDL 流排队字节加设备缓冲帧估算，扣除刚推入帧，不含 OS/驱动不确定延迟。
    return queued_ms;
  }

  AudioPlaybackStats stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
  }

  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stream_ != nullptr) {
      SDL_ClearAudioStream(stream_);
    }
  }

  void Stop() {
    running_.store(false);
    std::lock_guard<std::mutex> lock(mutex_);
    CloseStream();
    if (audio_initialized_) {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      audio_initialized_ = false;
    }
  }

  bool running() const { return running_.load(); }

 private:
  bool EnsureStream(const AudioFrameView& frame) {
    const SDL_AudioFormat format = BitsToSdlFormat(frame.bits_per_sample);
    if (format == SDL_AUDIO_UNKNOWN) {
      return false;
    }
    if (stream_ != nullptr && format_ == format &&
        sample_rate_ == frame.sample_rate &&
        channels_ == frame.number_of_channels) {
      return true;
    }

    CloseStream();
    SDL_AudioSpec spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.format = format;
    spec.channels = static_cast<int>(frame.number_of_channels);
    spec.freq = static_cast<int>(frame.sample_rate);
    SDL_AudioDeviceID device_id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    std::string ignored_error;
    if (!ResolveConfiguredDevice(false, options_.device_name, &device_id,
                                 &ignored_error)) {
      return false;
    }
    stream_ =
        SDL_OpenAudioDeviceStream(device_id, &spec, nullptr, nullptr);
    if (stream_ == nullptr) {
      return false;
    }
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
      CloseStream();
      return false;
    }
    format_ = format;
    sample_rate_ = frame.sample_rate;
    channels_ = frame.number_of_channels;
    return true;
  }

  void CloseStream() {
    if (stream_ != nullptr) {
      SDL_DestroyAudioStream(stream_);
      stream_ = nullptr;
    }
    format_ = SDL_AUDIO_UNKNOWN;
    sample_rate_ = 0;
    channels_ = 0;
  }

  AudioPlaybackOptions options_;
  SDL_AudioStream* stream_ = nullptr;
  SDL_AudioFormat format_ = SDL_AUDIO_UNKNOWN;
  size_t sample_rate_ = 0;
  size_t channels_ = 0;
  mutable std::mutex mutex_;
  AudioPlaybackStats stats_;
  std::vector<char> discard_buffer_;
  std::atomic<bool> running_{false};
  bool audio_initialized_ = false;
};

AudioCapture::AudioCapture() : impl_(new Impl()) {}

AudioCapture::~AudioCapture() = default;

bool AudioCapture::Start(const AudioCaptureOptions& options,
                         const AudioFrameCallback& callback,
                         std::string* error_message) {
  return impl_->Start(options, callback, error_message);
}

void AudioCapture::Stop() { impl_->Stop(); }

bool AudioCapture::running() const { return impl_->running(); }

AudioPlayback::AudioPlayback() : impl_(new Impl()) {}

AudioPlayback::~AudioPlayback() = default;

bool AudioPlayback::Start(const AudioPlaybackOptions& options,
                          std::string* error_message) {
  return impl_->Start(options, error_message);
}

bool AudioPlayback::PushFrame(const AudioFrameView& frame) {
  return impl_->PushFrame(frame);
}

size_t AudioPlayback::queued_duration_ms() const {
  return impl_->queued_duration_ms();
}

AudioPlaybackStats AudioPlayback::stats() const { return impl_->stats(); }

void AudioPlayback::Clear() { impl_->Clear(); }

void AudioPlayback::Stop() { impl_->Stop(); }

bool AudioPlayback::running() const { return impl_->running(); }

}  // 命名空间 rtc_audio
