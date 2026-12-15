// Rockchip RGA 硬件加速的相机像素转换 + 降采样。
//
// 一次 improcess 调用完成「UYVY/YUYV/NV12 1920x1080 → I420 640x360」，
// 替代 CPU 上的两步（libyuv 全分辨率格式转换 + libyuv I420Scale）。
// 仅用于 RK3588 等带 RGA 2D 加速引擎的 Rockchip 平台；Jetson 走 CUDA 实现，
// 其它平台走 libyuv CPU 实现。

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace rtc_camera {
namespace single {

class RgaI420Downscaler {
 public:
  RgaI420Downscaler();
  ~RgaI420Downscaler();

  RgaI420Downscaler(const RgaI420Downscaler&) = delete;
  RgaI420Downscaler& operator=(const RgaI420Downscaler&) = delete;

  // 当前进程/设备是否可用 RGA（首次调用会尝试打开 /dev/rga）。
  bool Supported() const;

  // src 为相机原始帧（UYVY/YUYV/NV12，来自 V4L2 mmap 或普通内存），
  // dst 为紧密排列的目标 I420（dst_stride = dst_width）。
  bool Convert(const uint8_t* src,
               size_t src_size,
               uint32_t pixel_format,
               int src_width,
               int src_height,
               size_t src_stride_bytes,
               uint8_t* dst,
               int dst_width,
               int dst_height,
               std::string* error_message);

  // 零拷贝版本：src_fd 是相机 V4L2 缓冲导出的 dma-buf fd，RGA 直接读取，
  // 省去把整帧（1920x1080 UYVY 约 4.1MB）拷进 dma32 缓冲的开销。
  bool ConvertFromDmaBuf(int src_fd,
                         uint32_t pixel_format,
                         int src_width,
                         int src_height,
                         uint8_t* dst,
                         int dst_width,
                         int dst_height,
                         std::string* error_message);

 private:
  // 指针路径与 dma-buf 路径共用的 RGA 处理：src_fd 为源 dma-buf，
  // dst 为紧密 I420 输出（从内部 dma32 缓冲拷出）。
  bool ConvertFdToI420Locked(int src_fd,
                             uint32_t pixel_format,
                             int src_width,
                             int src_height,
                             uint8_t* dst,
                             int dst_width,
                             int dst_height,
                             std::string* error_message);

  struct Impl;
  Impl* impl_ = nullptr;
};

}  // 命名空间 single
}  // 命名空间 rtc_camera
