#pragma once

#include <opencv2/core.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rtc_edge {

cv::Mat StitchI420(const cv::Mat& left, const cv::Mat& right);

class DirectImageSource {
 public:
  // output_width/output_height 是每路输出 I420 的尺寸（也是共享内存快照尺寸）。
  // 单路环视用 640×360；双目用 1280×720，Send 时由 StitchI420 左右拼成 2560×720。
  // 画面保持未交错的左右并排（SBS）；console 端按 I 键自己做列交错显示。
  DirectImageSource(const std::vector<std::string>& devices,
                    const std::vector<std::string>& camera_names,
                    int output_width = 640, int output_height = 360);
  ~DirectImageSource();
  void RequestStop();
  bool TakeI420(cv::Mat* output, std::chrono::milliseconds timeout);
  uint64_t received() const { return received_.load(); }

 private:
  struct Input;
  void Run(size_t index);
  std::vector<std::unique_ptr<Input>> inputs_;
  std::vector<std::thread> workers_;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::atomic<bool> stopped_{false};
  std::atomic<uint64_t> received_{0};
  std::string error_;
  int output_width_ = 640;
  int output_height_ = 360;
};

}