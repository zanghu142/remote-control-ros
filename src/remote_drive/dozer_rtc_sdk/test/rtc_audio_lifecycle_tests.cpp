#include <c_rtc.h>

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
// 只使用本机地址，不依赖信令服务器或声卡。
RtcErrorCode InitWithDelay(int delay) {
  RtcInitParams params{};
  params.config_filepath = "rtc_audio_lifecycle_test.cfg";
  std::ofstream file(params.config_filepath);
  file << R"({"api_server":"127.0.0.1:1","signaling_server":"127.0.0.1:1/signaling",)"
       << R"("use_NVDEC":false,"audio":{"processing":{"aec":{"enabled":true},)"
       << R"("stream_delay_base_ms":)" << delay << "}}}";
  file.close();
  if (!file) throw std::runtime_error("write test config");
  const auto result = RtcInitAgentV2(params);
  if (std::remove(params.config_filepath) != 0)
    throw std::runtime_error("remove test config");
  return result;
}
}  // 匿名命名空间

int main() {
  for (int invalid : {-1, 301}) {
    if (InitWithDelay(invalid) != Failed) {
      std::cerr << "accepted invalid stream_delay_base_ms" << std::endl;
      return 1;
    }
  }
  for (int delay : {0, 300}) {
    if (InitWithDelay(delay) != OK || RtcAddExternalAudioSource("mic", High) != OK) {
      std::cerr << "audio initialization failed" << std::endl;
      return 1;
    }
    int16_t samples[480]{};
    const RtcPCMData frame{16, 48000, 1, 480, samples, sizeof(samples)};
    std::promise<RtcErrorCode> first;
    std::atomic<bool> done{false};
    std::thread render([&] {
      first.set_value(RtcProcessAudioRenderFrame(&frame, 10));
      while (!done.load()) {
        RtcProcessAudioRenderFrame(&frame, 10);
        std::this_thread::yield();
      }
    });
    const auto initial = first.get_future().get();
    RtcDestoryAgent();
    done.store(true);
    render.join();
    if (initial != OK || RtcAudioEchoCancellationEnabled() ||
        RtcProcessAudioRenderFrame(&frame, 10) != AgentNotInited) {
      std::cerr << "unexpected render status across shutdown" << std::endl;
      return 1;
    }
  }
  return 0;
}
