#include "rtc_external_audio_device.h"
#include "rtc_audio_config.h"

#include <api/scoped_refptr.h>
#include <rtc_base/ref_counted_object.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <future>
#include <random>
#include "statistics/rtc_statistics.h"
#include <api/stats/rtcstats_objects.h>
#include <mutex>
#include <string>
#include <vector>

namespace {

void Check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << std::endl;
    std::exit(1);
  }
}

class FakeAudioTransport : public webrtc::AudioTransport {
 public:
  int32_t RecordedDataIsAvailable(const void* audio_samples,
                                  size_t sample_count,
                                  size_t bytes_per_sample,
                                  size_t channel_count,
                                  uint32_t sample_rate,
                                  uint32_t total_delay_ms,
                                  int32_t clock_drift,
                                  uint32_t current_mic_level,
                                  bool key_pressed,
                                  uint32_t& new_mic_level) override {
    if (on_recorded) {
      on_recorded(static_cast<const int16_t*>(audio_samples), sample_count);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ++recorded_calls_;
    recorded_sample_count_ = sample_count;
    recorded_bytes_per_sample_ = bytes_per_sample;
    recorded_channel_count_ = channel_count;
    recorded_sample_rate_ = sample_rate;
    recorded_first_sample_ =
        audio_samples == nullptr
            ? 0
            : static_cast<const int16_t*>(audio_samples)[0];
    new_mic_level = current_mic_level;
    condition_.notify_all();
    return 0;
  }

  int32_t NeedMorePlayData(size_t sample_count,
                           size_t bytes_per_sample,
                           size_t channel_count,
                           uint32_t sample_rate,
                           void* audio_samples,
                           size_t& samples_out,
                           int64_t* elapsed_time_ms,
                           int64_t* ntp_time_ms) override {
    if (on_playout) on_playout();
    if (audio_samples != nullptr) {
      std::memset(audio_samples, 0, sample_count * bytes_per_sample);
    }
    samples_out = sample_count;
    if (elapsed_time_ms != nullptr) {
      *elapsed_time_ms = 0;
    }
    if (ntp_time_ms != nullptr) {
      *ntp_time_ms = 0;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ++playout_calls_;
    playout_sample_count_ = sample_count;
    playout_bytes_per_sample_ = bytes_per_sample;
    playout_channel_count_ = channel_count;
    playout_sample_rate_ = sample_rate;
    condition_.notify_all();
    return 0;
  }

  void PullRenderData(int bits_per_sample,
                      int sample_rate,
                      size_t channel_count,
                      size_t frame_count,
                      void* audio_data,
                      int64_t* elapsed_time_ms,
                      int64_t* ntp_time_ms) override {
    if (audio_data != nullptr) {
      std::memset(audio_data, 0,
                  frame_count * channel_count * bits_per_sample / 8);
    }
  }

  std::function<void()> on_playout;
  std::function<void(const int16_t*, size_t)> on_recorded;

  bool WaitForPlayoutCalls(size_t expected_calls) {
    std::unique_lock<std::mutex> lock(mutex_);
    return condition_.wait_for(
        lock, std::chrono::milliseconds(500),
        [this, expected_calls]() { return playout_calls_ >= expected_calls; });
  }

  size_t recorded_calls() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return recorded_calls_;
  }

  size_t playout_calls() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return playout_calls_;
  }

  void CheckRecordedFormat(size_t channel_count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Check(recorded_sample_count_ == 480, "recorded sample count");
    Check(recorded_bytes_per_sample_ == sizeof(int16_t) * channel_count,
          "recorded bytes per sample");
    Check(recorded_channel_count_ == channel_count,
          "recorded channel count");
    Check(recorded_sample_rate_ == 48000, "recorded sample rate");
    Check(recorded_first_sample_ == 1234, "recorded PCM data");
  }

  void CheckPlayoutFormat() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Check(playout_sample_count_ == 480, "playout sample count");
    Check(playout_bytes_per_sample_ == sizeof(int16_t) * 2,
          "playout bytes per sample");
    Check(playout_channel_count_ == 2, "playout channel count");
    Check(playout_sample_rate_ == 48000, "playout sample rate");
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  size_t recorded_calls_ = 0;
  size_t playout_calls_ = 0;
  size_t recorded_sample_count_ = 0;
  size_t recorded_bytes_per_sample_ = 0;
  size_t recorded_channel_count_ = 0;
  uint32_t recorded_sample_rate_ = 0;
  int16_t recorded_first_sample_ = 0;
  size_t playout_sample_count_ = 0;
  size_t playout_bytes_per_sample_ = 0;
  size_t playout_channel_count_ = 0;
  uint32_t playout_sample_rate_ = 0;
};

vts_rtc::PCMData MakePcmData(std::vector<int16_t>* samples,
                             size_t channel_count = 1) {
  vts_rtc::PCMData pcm_data;
  pcm_data.bits_per_sample = 16;
  pcm_data.sample_rate = 48000;
  pcm_data.number_of_channels = channel_count;
  pcm_data.number_of_frames = samples->size() / channel_count;
  pcm_data.buffer = samples->data();
  pcm_data.sz_buffer = samples->size() * sizeof((*samples)[0]);
  return pcm_data;
}

void TestAudioStats() {
  RtcStatistics stats;
  stats.AddSessionReceiversMediaSsrcVsId(1, "mic", 42);
  vts_rtc::AudioNetStats received, sent;
  stats.SetStatisticsReportCallback([&](vts_rtc::SessionId, const vts_rtc::NetStats& report) {
    (report.input ? received : sent) = report.audio_stats;
  });
  for (int i = 1; i <= 2; ++i) {
    auto report = webrtc::RTCStatsReport::Create(i * 500000);
    auto inbound = std::make_unique<webrtc::RTCInboundRTPStreamStats>("in", i * 500000);
    inbound->kind = std::string("audio");
    inbound->ssrc = 42u;
    inbound->bytes_received = uint64_t(1000 * i);
    inbound->jitter = 0.012;
    inbound->packets_lost = 3;
    inbound->track_id = std::string("track");
    auto track = std::make_unique<webrtc::RTCMediaStreamTrackStats>("track", i * 500000, "audio");
    track->jitter_buffer_delay = 5.0;
    track->jitter_buffer_emitted_count = uint64_t(100);
    track->concealed_samples = uint64_t(4);
    track->total_samples_received = uint64_t(200);
    auto outbound = std::make_unique<webrtc::RTCOutboundRTPStreamStats>("out", i * 500000);
    outbound->kind = std::string("audio");
    outbound->ssrc = 42u;
    outbound->bytes_sent = uint64_t(2000 * i);
    report->AddStats(std::move(inbound));
    report->AddStats(std::move(track));
    report->AddStats(std::move(outbound));
    stats.OnStatisticsReport(1, report);
  }
  Check(received.sourceid == "mic" && received.bitrate_bps == 16000 &&
        sent.bitrate_bps == 32000, "independent half-second RTP rates");
  Check(received.jitter_ms == 12 && received.packets_lost == 3 &&
        received.jitter_buffer_delay_ms == 50 && received.concealed_samples == 4 &&
        received.concealed_sample_ratio == 0.02, "RTP and track metrics");
}

void TestProcessing() {
  using Status = RtcAudioEchoCanceller::Status;
  std::vector<int16_t> samples(480, 1234), output;
  const auto original = samples;
  RtcAudioEchoCanceller disabled;
  Check(disabled.status() == Status::Disabled &&
        !disabled.ProcessCaptureFrame(samples.data(), 48000, 1, 480, &output) &&
        samples == original, "disabled processing preserves input");
  vts_rtc::AudioProcessingConfig config;
  config.aec_enabled = true;
  RtcAudioEchoCanceller apm(config);
  Check(apm.status() == Status::Waiting && !apm.echo_cancellation_enabled(),
        "AEC waits for both streams");
  Check(apm.ProcessCaptureFrame(samples.data(), 48000, 1, 480, &output) &&
        apm.status() == Status::Waiting && !apm.echo_cancellation_enabled(),
        "capture alone does not activate AEC");
  for (size_t rate : {44100, 48000}) {
    const size_t frames = rate == 44100 ? 441 : 479;
    Check(!apm.ProcessRenderFrame(samples.data(), rate, 1, frames, 0) &&
          !apm.ProcessCaptureFrame(samples.data(), rate, 1, frames, &output) &&
          samples == original && apm.status() == Status::UnsupportedFormat,
          "unsupported PCM bypass preserves input");
  }

  // 固定种子的宽带噪声，模拟衰减一半、延迟 60 ms 的单路径回声。
  std::mt19937 rng(42);
  std::vector<std::vector<int16_t>> delay(6, std::vector<int16_t>(480));
  double before = 0, after = 0;
  for (size_t i = 0; i < 800; ++i) {
    auto& echo = delay[i % delay.size()];
    for (auto& sample : samples) sample = static_cast<int>(rng() % 16001) - 8000;
    Check(apm.ProcessRenderFrame(samples.data(), 48000, 1, 480, 0), "render reference");
    Check(apm.ProcessCaptureFrame(echo.data(), 48000, 1, 480, &output) &&
          output.size() == echo.size(), "capture processing");
    for (size_t j = 0; j < samples.size(); ++j) {
      if (i >= 600) {
        before += static_cast<double>(echo[j]) * echo[j];
        after += static_cast<double>(output[j]) * output[j];
      }
      echo[j] = samples[j] / 2;
    }
  }
  Check(apm.status() == Status::Active && apm.echo_cancellation_enabled(),
        "AEC recovers after valid frames");
  std::cout << "Synthetic echo energy ratio: " << after / before << std::endl;
  Check(before > 0 && after < before * 0.5, "synthetic echo suppression");
}

void TestMixedRateEchoAndDoubleTalk() {
  vts_rtc::AudioProcessingConfig config;
  config.aec_enabled = true;
  RtcAudioEchoCanceller apm(config);
  std::mt19937 rng(82);
  std::vector<int16_t> render(160), capture(480), output;
  std::vector<std::vector<int16_t>> delay(8, capture);
  double echo_input = 0, echo_output = 0, local_input = 0, mixed_output = 0;
  // 模拟 16 kHz 解码、48 kHz 采集。先只播放远端，再加入独立的近端信号。
  for (size_t i = 0; i < 1000; ++i) {
    for (auto& sample : render) sample = static_cast<int>(rng() % 16001) - 8000;
    Check(apm.ProcessRenderFrame(render.data(), 16000, 1, 160, 20),
          "mixed-rate render reference");
    auto& echo = delay[i % delay.size()];
    for (size_t j = 0; j < capture.size(); ++j) {
      const double phase = (i * 480 + j) * (6.283185307 * 187 / 48000);
      const int local = i < 800 ? 0 : static_cast<int>(
          (0.65 + 0.35 * std::sin(phase / 50)) *
          (10000 * std::sin(phase) + 5000 * std::sin(3 * phase) +
           3500 * std::sin(5 * phase)));
      capture[j] = echo[j] + local;
      if (i >= 600 && i < 800) echo_input += echo[j] * echo[j];
      if (i >= 900) local_input += local * local;
      echo[j] = render[j / 3] / 2;
    }
    Check(apm.ProcessCaptureFrame(capture.data(), 48000, 1, 480, &output) &&
          output.size() == capture.size(), "mixed-rate capture");
    for (auto sample : output) {
      if (i >= 600 && i < 800) echo_output += sample * sample;
      if (i >= 900) mixed_output += sample * sample;
    }
  }
  std::cout << "Mixed-rate echo energy ratio: " << echo_output / echo_input
            << ", double-talk output/local: " << mixed_output / local_input << std::endl;
  Check(echo_output < 0.5 * echo_input, "mixed-rate echo suppression");
  Check(mixed_output > 0.50 * local_input, "preserve audio during double-talk");
}

void TestFullDuplexAudioTransport() {
  // 与车端配置一致，覆盖 AEC、降噪和自动增益同时工作的情况。
  vts_rtc::AudioProcessingConfig config;
  config.aec_enabled = config.high_pass_filter_enabled = true;
  config.voice_detection_enabled = config.noise_suppression_enabled = true;
  config.noise_suppression_level = 2;
  config.agc1_enabled = true;
  config.agc1_target_level_dbfs = config.agc1_compression_gain_db = 6;
  config.residual_echo_detector_enabled = config.level_estimation_enabled = true;
  FakeAudioTransport transport;
  rtc::scoped_refptr<RtcExternalAudioDeviceModule> module =
      new rtc::RefCountedObject<RtcExternalAudioDeviceModule>(config);
  Check(module->Init() == 0 && module->RegisterAudioCallback(&transport) == 0 &&
        module->InitRecording() == 0 && module->StartRecording() == 0,
        "initialize full-duplex recording");

  // 远端持续播放，近端两次插话。直接检查送入 AudioTransport 的信号，
  // 用正交投影识别近端基频，避免把残留回声或底噪当成插话成功。
  constexpr double kPhaseStep = 6.283185307179586 * 300 / 48000;
  std::mt19937 rng(241);
  std::vector<int16_t> render(480), mic(480);
  std::vector<std::vector<int16_t>> delay(8, mic);
  double echo_energy = 0, output_energy = 0;
  size_t detected[2] = {};
  for (size_t i = 0; i < 1000; ++i) {
    for (auto& sample : render) sample = static_cast<int>(rng() % 16001) - 8000;
    Check(module->ProcessRenderFrame(render.data(), 48000, 1, 480, 20),
          "continuous playback reference");
    const bool talking = (i >= 600 && i < 700) || (i >= 800 && i < 900);
    const bool echo_only = (i >= 500 && i < 600) || i >= 950;
    auto& echo = delay[i % delay.size()];
    for (size_t j = 0; j < mic.size(); ++j) {
      const double phase = kPhaseStep * (i * mic.size() + j);
      const int local = talking ? static_cast<int>(
          (0.7 + 0.3 * std::sin(phase / 75)) *
          (8000 * std::sin(phase) + 3000 * std::sin(2 * phase))) : 0;
      mic[j] = local + echo[j];
      if (echo_only) echo_energy += echo[j] * echo[j];
      echo[j] = render[j] / 2;
    }
    transport.on_recorded = [&, i, talking, echo_only](const int16_t* data, size_t count) {
      Check(data && count == mic.size(), "full-duplex PCM format");
      double sin_sum = 0, cos_sum = 0;
      for (size_t j = 0; j < count; ++j) {
        if (echo_only) output_energy += data[j] * data[j];
        if (talking) {
          sin_sum += data[j] * std::sin(kPhaseStep * j);
          cos_sum += data[j] * std::cos(kPhaseStep * j);
        }
      }
      if (talking && 2 * std::hypot(sin_sum, cos_sum) / count > 800) {
        ++detected[i >= 800 ? 1 : 0];
      }
    };
    Check(module->PushRecordedData(MakePcmData(&mic)) &&
          transport.recorded_calls() == i + 1, "send every frame during playback");
  }
  std::cout << "Full duplex: near-end frames " << detected[0] << "/100, "
            << detected[1] << "/100, echo energy ratio "
            << output_energy / echo_energy << std::endl;
  Check(detected[0] >= 90 && detected[1] >= 90, "preserve both interruptions");
  Check(echo_energy > 0 && output_energy < 0.5 * echo_energy, "suppress far-end echo");
  Check(module->Terminate() == 0, "terminate full-duplex recording");
  transport.on_recorded = nullptr;
}

void TestAudioNetworkConfig() {
  using nlohmann::json;
  vts_rtc::AudioNetworkConfig config;
  Check(ParseAudioNetworkConfig(json::object(), &config) &&
        config.network_adaptor < 0 && config.min_delay_ms < 0 &&
        config.max_packets < 0 && config.max_bitrate_bps < 0, "legacy defaults");
  json audio = {{"codec", {{"audio_network_adaptor", true}, {"max_bitrate_bps", 32000}}},
                {"jitter_buffer", {{"audio_jitter_buffer_min_delay_ms", 20},
                                   {"audio_jitter_buffer_max_packets", 100}}}};
  Check(ParseAudioNetworkConfig(audio, &config) && config.network_adaptor == 1 &&
        config.min_delay_ms == 20 && config.max_packets == 100 &&
        config.max_bitrate_bps == 32000, "network settings");
  audio["codec"]["max_bitrate_bps"] = 5999;
  Check(!ParseAudioNetworkConfig(audio, &config), "bitrate below range");
  audio["codec"] = {{"audio_network_adaptor", 1}};
  Check(!ParseAudioNetworkConfig(audio, &config), "boolean required");
  audio.erase("codec");
  audio["jitter_buffer"]["audio_jitter_buffer_min_delay_ms"] = -1;
  Check(!ParseAudioNetworkConfig(audio, &config), "negative jitter delay");
}

void TestRecordingAndPlayout() {
  rtc::scoped_refptr<RtcExternalAudioDeviceModule> module =
      new rtc::RefCountedObject<RtcExternalAudioDeviceModule>();
  FakeAudioTransport transport;
  std::vector<int16_t> samples(480, 1234);
  vts_rtc::PCMData pcm_data = MakePcmData(&samples);

  Check(!module->PushRecordedData(pcm_data),
        "reject recording before initialization");
  Check(module->RegisterAudioCallback(&transport) == 0,
        "register audio callback");
  Check(module->Init() == 0, "initialize audio device");

  bool available = false;
  Check(module->PlayoutIsAvailable(&available) == 0 && available,
        "playout is available");
  Check(module->InitPlayout() == 0, "initialize playout");
  Check(module->StartPlayout() == 0, "start playout");
  Check(transport.WaitForPlayoutCalls(3), "drive WebRTC playout");
  transport.CheckPlayoutFormat();
  Check(module->StopPlayout() == 0, "stop playout");
  const size_t stopped_playout_calls = transport.playout_calls();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  Check(transport.playout_calls() == stopped_playout_calls,
        "playout stops producing frames");

  Check(module->InitRecording() == 0, "initialize recording");
  Check(module->StartRecording() == 0, "start recording");
  Check(module->PushRecordedData(pcm_data), "push valid PCM frame");
  Check(transport.recorded_calls() == 1, "recording callback count");
  transport.CheckRecordedFormat(1);

  std::vector<int16_t> stereo_samples(480 * 2, 1234);
  vts_rtc::PCMData stereo_pcm_data = MakePcmData(&stereo_samples, 2);
  Check(module->PushRecordedData(stereo_pcm_data),
        "push valid stereo PCM frame");
  Check(transport.recorded_calls() == 2, "stereo recording callback count");
  transport.CheckRecordedFormat(2);
  Check(module->StopRecording() == 0, "stop recording");
  Check(!module->PushRecordedData(pcm_data),
        "reject recording after stop");
  Check(module->Terminate() == 0, "terminate audio device");
}

void TestConcurrentCallbacks() {
  FakeAudioTransport transport;
  rtc::scoped_refptr<RtcExternalAudioDeviceModule> module =
      new rtc::RefCountedObject<RtcExternalAudioDeviceModule>();
  std::promise<void> entered, release;
  auto resume = release.get_future().share();
  bool first = true;
  transport.on_playout = [&] {
    if (!first) return;
    first = false;
    entered.set_value();
    resume.wait();
  };
  module->RegisterAudioCallback(&transport);
  module->Init();
  module->InitRecording();
  module->StartRecording();
  module->InitPlayout();
  Check(module->StartPlayout() == 0, "start blocked playout");
  Check(entered.get_future().wait_for(std::chrono::seconds(2)) ==
            std::future_status::ready, "playout entered callback");
  auto capture = std::async(std::launch::async, [&] {
    std::vector<int16_t> samples(480, 1234);
    return module->PushRecordedData(MakePcmData(&samples));
  });
  Check(capture.wait_for(std::chrono::seconds(2)) == std::future_status::ready &&
            capture.get(), "blocked playout does not stall capture");
  auto stop = std::async(std::launch::async, [&] { return module->Terminate(); });
  Check(stop.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout,
        "terminate waits for outstanding callback");
  release.set_value();
  Check(stop.get() == 0 && !module->Playing(), "terminate drains callbacks");
}

void TestRejectInvalidPcm() {
  rtc::scoped_refptr<RtcExternalAudioDeviceModule> module =
      new rtc::RefCountedObject<RtcExternalAudioDeviceModule>();
  FakeAudioTransport transport;
  std::vector<int16_t> samples(480, 0);
  vts_rtc::PCMData pcm_data = MakePcmData(&samples);

  Check(module->RegisterAudioCallback(&transport) == 0,
        "register validation callback");
  Check(module->Init() == 0, "initialize validation device");
  Check(module->InitRecording() == 0, "initialize validation recording");
  Check(module->StartRecording() == 0, "start validation recording");

  pcm_data.bits_per_sample = 24;
  Check(!module->PushRecordedData(pcm_data), "reject non-16-bit PCM");
  pcm_data.bits_per_sample = 16;
  pcm_data.sample_rate = 12000;
  Check(!module->PushRecordedData(pcm_data), "reject unsupported sample rate");
  pcm_data.sample_rate = 48000;
  pcm_data.number_of_frames = 479;
  Check(!module->PushRecordedData(pcm_data), "reject non-10-ms PCM frame");
  pcm_data.number_of_frames = 480;
  pcm_data.sz_buffer -= sizeof(int16_t);
  Check(!module->PushRecordedData(pcm_data), "reject invalid PCM byte size");
  Check(transport.recorded_calls() == 0,
        "invalid PCM never reaches WebRTC");
}

}  // 匿名命名空间

int main() {
  TestAudioStats();
  TestProcessing();
  TestMixedRateEchoAndDoubleTalk();
  TestFullDuplexAudioTransport();
  TestAudioNetworkConfig();
  TestRecordingAndPlayout();
  TestConcurrentCallbacks();
  TestRejectInvalidPcm();
  std::cout << "rtc_external_audio_device_tests passed" << std::endl;
  return 0;
}
