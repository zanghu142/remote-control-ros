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
// 每眼隔列取样（只取偶数列 → 640×720）后左右并排 → 1280×720。
// 仍是不交错的 SBS 布局；console 端按 I 键再做逐列交错显示。
cv::Mat SampleStitchI420(const cv::Mat& left, const cv::Mat& right);

class DirectImageSource {
 public:
  // output_width/output_height 是每路输出 I420 的尺寸（也是共享内存快照尺寸）。
  // 单路环视用 640×360；双目用 1280×720，Send 时 SampleStitchI420 隔列取样
  // 后左右拼成 1280×720（每眼 640×720）。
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