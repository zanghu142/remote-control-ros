#include "rtc_audio/audio_device.h"

#include <SDL3/SDL.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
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

void TestResolveDefaultDevice() {
  std::vector<rtc_audio::AudioDeviceInfo> devices;
  uint32_t device_id = 99;
  std::string error;
  Check(rtc_audio::ResolveAudioDeviceName(devices, "default", &device_id,
                                          &error),
        "resolve default device");
  Check(device_id == rtc_audio::kSystemDefaultDeviceId,
        "default device ID");
}

void TestResolveNamedDevice() {
  std::vector<rtc_audio::AudioDeviceInfo> devices;
  rtc_audio::AudioDeviceInfo microphone;
  microphone.id = 42;
  microphone.name = "USB microphone";
  devices.push_back(microphone);

  uint32_t device_id = 0;
  std::string error;
  Check(rtc_audio::ResolveAudioDeviceName(
            devices, "USB microphone", &device_id, &error),
        "resolve named device");
  Check(device_id == 42, "named device ID");
}

void TestRejectUnknownDevice() {
  std::vector<rtc_audio::AudioDeviceInfo> devices;
  uint32_t device_id = 0;
  std::string error;
  Check(!rtc_audio::ResolveAudioDeviceName(
            devices, "missing device", &device_id, &error),
        "reject unknown device");
  Check(error.find("missing device") != std::string::npos,
        "unknown device error");
}

void TestRejectFractionalCaptureFrame() {
  rtc_audio::AudioCapture capture;
  rtc_audio::AudioCaptureOptions options;
  options.sample_rate = 44100;
  std::string error;
  Check(!capture.Start(options, [](const rtc_audio::AudioFrameView&) {}, &error) &&
            error.find("48000") != std::string::npos,
        "reject 44100 Hz with supported rates");
  options.sample_rate = 48000;
  options.frame_duration_ms = 7;
  Check(!capture.Start(options, [](const rtc_audio::AudioFrameView&) {},
                       &error),
        "reject fractional capture frame");
  Check(error.find("Invalid audio capture format") != std::string::npos,
        "fractional capture frame error");
}

void TestDummyCaptureHandlesOversizedDeviceBlocks() {
  Check(SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_AUDIODRIVER",
                                   "dummy", true),
        "select SDL dummy audio driver");
  Check(SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1920"),
        "set large dummy capture block");

  std::mutex mutex;
  std::condition_variable condition;
  size_t received_frames = 0;
  rtc_audio::AudioCapture capture;
  rtc_audio::AudioCaptureOptions options;
  options.sample_rate = 48000;
  options.channels = 1;
  options.frame_duration_ms = 10;
  std::string error;
  Check(capture.Start(
            options,
            [&](const rtc_audio::AudioFrameView& frame) {
              std::lock_guard<std::mutex> lock(mutex);
              Check(frame.number_of_frames == 480, "10 ms capture packet");
              ++received_frames;
              condition.notify_all();
            },
            &error),
        std::string("start dummy capture: ") + error);

  {
    std::unique_lock<std::mutex> lock(mutex);
    Check(condition.wait_for(lock, std::chrono::seconds(2),
                             [&]() { return received_frames > 0; }),
          "capture frame from oversized device block");
    // 每个 40 ms 设备块应产出四帧。为调度抖动留出余量，旧实现只能达到约 50 Hz。
    const auto start = std::chrono::steady_clock::now();
    const size_t initial = received_frames;
    const bool continuous = condition.wait_for(
        lock, std::chrono::milliseconds(750),
        [&]() { return received_frames >= initial + 48; });
    std::cout << "40 ms capture blocks: " << received_frames - initial
              << " packets in " << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start).count() << " ms\n";
    Check(continuous, "preserve capture packets from large device blocks");
  }
  capture.Stop();
}

void TestDummyPlayback() {
  Check(SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_AUDIODRIVER",
                                   "dummy", true),
        "select SDL dummy audio driver");
  Check(SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "480"),
        "set dummy playback block");
  rtc_audio::AudioPlayback playback;
  rtc_audio::AudioPlaybackOptions options;
  std::string error;
  const bool started = playback.Start(options, &error);
  Check(started, std::string("start dummy playback: ") + error);

  std::vector<int16_t> samples(480, 0);
  rtc_audio::AudioFrameView frame;
  frame.bits_per_sample = 16;
  frame.sample_rate = 48000;
  frame.number_of_channels = 1;
  frame.number_of_frames = samples.size();
  frame.data = samples.data();
  frame.data_size = samples.size() * sizeof(samples[0]);
  for (int i = 0; i < 100; ++i) {
    Check(playback.PushFrame(frame), "queue dummy playback frame");
  }
  const auto stats = playback.stats();
  Check(stats.pushed_frames == 100, "count successfully queued frames");
  Check(stats.dropped_old_frames > 0, "drop complete old playback frames");
  Check(stats.hard_clears == 0, "avoid clearing a normal playback queue");
  Check(playback.queued_duration_ms() <= 100,
        "keep estimated playback delay bounded");
  frame.data_size--;
  Check(!playback.PushFrame(frame), "reject malformed playback frame");
  Check(playback.stats().failed_pushes == 1, "count failed playback frame");
  playback.Stop();
  Check(playback.Start(options, &error), "restart dummy playback");
  frame.sample_rate = 16000;
  frame.number_of_channels = 2;
  frame.number_of_frames = 160;
  frame.data_size = 320 * sizeof(int16_t);
  for (int i = 0; i < 100; ++i) {
    Check(playback.PushFrame(frame), "queue stereo playback frame");
  }
  const auto stereo = playback.stats();
  Check(stereo.pushed_frames == 200 && stereo.failed_pushes == 1 &&
        stereo.dropped_old_frames > stats.dropped_old_frames &&
        stereo.hard_clears == 0 && playback.queued_duration_ms() <= 100,
        "preserve counters and bound stereo queue across restart");
  playback.Stop();
}

}  // 匿名命名空间

int main() {
  TestResolveDefaultDevice();
  TestResolveNamedDevice();
  TestRejectUnknownDevice();
  TestRejectFractionalCaptureFrame();
  TestDummyCaptureHandlesOversizedDeviceBlocks();
  TestDummyPlayback();
  std::cout << "rtc_audio_device_tests passed" << std::endl;
  return 0;
}
