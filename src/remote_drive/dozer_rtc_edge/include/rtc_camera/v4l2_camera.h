#pragma once

#include "rtc_camera/camera_capture_options.h"

#include <linux/videodev2.h>
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace rtc_camera {

class V4l2CameraDevice;

bool WaitForCapturedFrames(V4l2CameraDevice* first,
                           V4l2CameraDevice* second,
                           bool* first_ready,
                           bool* second_ready);

class V4l2CameraDevice {
 public:
  struct CapturedFrame {
    const uint8_t* data = nullptr;
    size_t bytes_used = 0;
    uint32_t buffer_index = 0;
    // 该帧所在 V4L2 缓冲导出的 dma-buf fd（-1 表示驱动不支持 EXPBUF）。
    // 供 RGA 等硬件模块零拷贝使用，生命周期与采集缓冲一致。
    int dma_buf_fd = -1;
  };

  ~V4l2CameraDevice();

  void Open(const CameraCaptureOptions& options);
  void Close();

  bool DequeueCapturedFrame(CapturedFrame* frame);
  bool DequeueReadyCapturedFrame(CapturedFrame* frame);
  void RequeueCapturedFrame(CapturedFrame* frame);

  uint32_t pixel_format() const;
  bool is_nv12() const;
  uint32_t width() const;
  uint32_t height() const;
  size_t bytes_per_line() const;
  const std::string& device_path() const;

 private:
  friend bool WaitForCapturedFrames(V4l2CameraDevice* first,
                                    V4l2CameraDevice* second,
                                    bool* first_ready,
                                    bool* second_ready);

  void ConfigureFormat(const CameraCaptureOptions& options);
  void InitMmap(int requested_count);
  void QueueAllBuffers();
  void StartStreaming();
  void StopStreaming();

  // rkcif 等驱动只提供 multiplanar 接口（V4L2_CAP_VIDEO_CAPTURE_MPLANE），
  // 与 Jetson/GMSL 的单平面接口并存。下面几个辅助函数按设备能力选择字段。
  v4l2_buf_type buffer_type() const;
  uint32_t FormatWidth(const v4l2_format& format) const;
  uint32_t FormatHeight(const v4l2_format& format) const;
  uint32_t FormatPixelFormat(const v4l2_format& format) const;
  uint32_t FormatBytesPerLine(const v4l2_format& format) const;
  void SetFormatGeometry(v4l2_format* format,
                         uint32_t width,
                         uint32_t height,
                         uint32_t pixel_format) const;
  // 为单平面或多平面接口准备 v4l2_buffer，供 QUERYBUF/QBUF/DQBUF 使用。
  void PrepareBuffer(v4l2_buffer* buffer,
                     v4l2_plane* planes,
                     uint32_t index) const;

  struct MappedBuffer {
    void* start = nullptr;
    size_t length = 0;
    int dma_buf_fd = -1;
  };

  int fd_ = -1;
  int timeout_ms_ = 2000;
  bool streaming_started_ = false;
  bool multiplanar_ = false;
  uint32_t num_planes_ = 1;
  // EXPBUF 失败只提示一次，避免每路相机刷屏。
  bool has_logged_expbuf_failure_ = false;
  std::string device_path_;
  v4l2_format format_{};
  std::vector<MappedBuffer> buffers_;
};

void RunWarmup(V4l2CameraDevice& device,
               const CameraCaptureOptions& options);
std::string PixelFormatToString(uint32_t pixel_format);

}  // 命名空间 rtc_camera
