// 相机像素转换的 CPU 实现（libyuv），与 uyvy_to_i420_cuda.cu 提供同一接口。
//
// 目标平台不是 Jetson（没有 CUDA Runtime）时由 CMake 选择本文件代替 .cu 参与编译，
// 使 V4L2 直采在普通 aarch64/x86 Linux 上可用。两者只编译其一，不存在符号冲突。
//
// 与 CUDA 版的差异：
//   * 不做设备端零拷贝；V4L2 mmap 缓冲区本身可被 CPU 直接读取，因此 src_mmap_backed
//     仅为保持接口一致，不改变行为。
//   * 转换是同步的；异步接口（Enqueue/Dequeue）用输出帧队列模拟，语义与 CUDA 版一致：
//     Dequeue 返回的指针在下一次 Convert/Dequeue/DiscardPending 前有效。

#include "internal/uyvy_to_i420_cuda.h"

#include <libyuv/convert.h>

#include <deque>
#include <string>
#include <vector>

namespace rtc_camera {
namespace single {

namespace {

// 与 CUDA 版一致的待处理帧上限，避免消费者停摆时内存无界增长。
constexpr size_t kMaxPendingFrames = 8;

}  // namespace

struct UyvyToI420CudaConverter::Impl {
  size_t width = 0;
  size_t height = 0;
  size_t src_stride = 0;
  size_t y_stride = 0;
  size_t uv_stride = 0;
  size_t frame_size = 0;
  size_t required_src_size = 0;
  bool is_yuyv = false;
  bool is_nv12 = false;

  // 最近一次输出的 I420 帧，Convert/Dequeue 返回的指针指向这里。
  std::vector<uint8_t> current;
  std::deque<std::vector<uint8_t>> pending;

  bool ConvertInto(const uint8_t* src_host,
                   size_t src_size,
                   std::vector<uint8_t>* dst,
                   std::string* error_message) const {
    if (src_host == nullptr) {
      if (error_message != nullptr) {
        *error_message = "Camera frame data must not be null";
      }
      return false;
    }
    if (src_size < required_src_size) {
      if (error_message != nullptr) {
        *error_message = "Camera frame is smaller than one image";
      }
      return false;
    }

    dst->resize(frame_size);
    uint8_t* dst_y = dst->data();
    uint8_t* dst_u = dst_y + y_stride * height;
    uint8_t* dst_v = dst_u + uv_stride * ((height + 1) / 2);

    int result = -1;
    const int width_px = static_cast<int>(width);
    const int height_px = static_cast<int>(height);
    const int src_stride_px = static_cast<int>(src_stride);
    const int y_stride_px = static_cast<int>(y_stride);
    const int uv_stride_px = static_cast<int>(uv_stride);

    if (is_nv12) {
      // NV12：Y 平面后紧跟交错 UV 平面。
      const uint8_t* src_y = src_host;
      const uint8_t* src_uv = src_host + src_stride * height;
      result = libyuv::NV12ToI420(src_y, src_stride_px, src_uv, src_stride_px,
                                  dst_y, y_stride_px, dst_u, uv_stride_px, dst_v,
                                  uv_stride_px, width_px, height_px);
    } else if (is_yuyv) {
      result = libyuv::YUY2ToI420(src_host, src_stride_px, dst_y, y_stride_px,
                                  dst_u, uv_stride_px, dst_v, uv_stride_px,
                                  width_px, height_px);
    } else {
      result = libyuv::UYVYToI420(src_host, src_stride_px, dst_y, y_stride_px,
                                  dst_u, uv_stride_px, dst_v, uv_stride_px,
                                  width_px, height_px);
    }

    if (result != 0) {
      if (error_message != nullptr) {
        *error_message = "libyuv I420 conversion failed";
      }
      return false;
    }
    return true;
  }
};

UyvyToI420CudaConverter::UyvyToI420CudaConverter() : impl_(new Impl()) {}

UyvyToI420CudaConverter::~UyvyToI420CudaConverter() { delete impl_; }

bool UyvyToI420CudaConverter::Init(size_t width,
                                   size_t height,
                                   size_t input_stride_bytes,
                                   bool is_yuyv,
                                   bool is_nv12,
                                   std::string* error_message) {
  if (width == 0 || height == 0 || input_stride_bytes == 0) {
    if (error_message != nullptr) {
      *error_message = "Camera frame geometry is invalid";
    }
    return false;
  }
  if ((width % 2) != 0 || (height % 2) != 0) {
    if (error_message != nullptr) {
      *error_message = "Camera frame width and height must be even";
    }
    return false;
  }
  if (is_yuyv && is_nv12) {
    if (error_message != nullptr) {
      *error_message = "Camera pixel format must be a single format";
    }
    return false;
  }
  // 行跨距至少要容纳一行像素：UYVY/YUYV 每像素 2 字节，NV12 的 Y 平面每像素 1 字节。
  const size_t minimum_stride = is_nv12 ? width : width * 2;
  if (input_stride_bytes < minimum_stride) {
    if (error_message != nullptr) {
      *error_message = "Camera frame stride is smaller than one row";
    }
    return false;
  }

  impl_->width = width;
  impl_->height = height;
  impl_->src_stride = input_stride_bytes;
  impl_->is_yuyv = is_yuyv;
  impl_->is_nv12 = is_nv12;
  // I420 各平面按宽度紧排，与 CUDA 版输出布局保持一致。
  impl_->y_stride = width;
  impl_->uv_stride = (width + 1) / 2;
  impl_->frame_size = impl_->y_stride * height + 2 * impl_->uv_stride * ((height + 1) / 2);
  impl_->required_src_size =
      is_nv12 ? impl_->src_stride * height * 3 / 2 : impl_->src_stride * height;
  impl_->current.clear();
  impl_->pending.clear();
  return true;
}

bool UyvyToI420CudaConverter::Convert(const uint8_t* src_host,
                                      size_t src_size,
                                      bool src_mmap_backed,
                                      const uint8_t** dst_host,
                                      size_t* dst_size,
                                      std::string* error_message) {
  (void)src_mmap_backed;  // CPU 直接读取 V4L2 mmap 内存，无需区分来源。
  if (dst_host == nullptr || dst_size == nullptr) {
    if (error_message != nullptr) {
      *error_message = "Converted frame output must not be null";
    }
    return false;
  }
  impl_->pending.clear();
  if (!impl_->ConvertInto(src_host, src_size, &impl_->current, error_message)) {
    return false;
  }
  *dst_host = impl_->current.data();
  *dst_size = impl_->current.size();
  return true;
}

bool UyvyToI420CudaConverter::Enqueue(const uint8_t* src_host,
                                      size_t src_size,
                                      bool src_mmap_backed,
                                      std::string* error_message) {
  (void)src_mmap_backed;
  if (impl_->pending.size() >= kMaxPendingFrames) {
    if (error_message != nullptr) {
      *error_message = "Too many pending camera frames";
    }
    return false;
  }
  std::vector<uint8_t> converted;
  if (!impl_->ConvertInto(src_host, src_size, &converted, error_message)) {
    return false;
  }
  impl_->pending.push_back(std::move(converted));
  return true;
}

bool UyvyToI420CudaConverter::Dequeue(const uint8_t** dst_host,
                                      size_t* dst_size,
                                      std::string* error_message) {
  if (dst_host == nullptr || dst_size == nullptr) {
    if (error_message != nullptr) {
      *error_message = "Converted frame output must not be null";
    }
    return false;
  }
  if (impl_->pending.empty()) {
    if (error_message != nullptr) {
      *error_message = "No asynchronous camera frame is pending";
    }
    return false;
  }
  impl_->current = std::move(impl_->pending.front());
  impl_->pending.pop_front();
  *dst_host = impl_->current.data();
  *dst_size = impl_->current.size();
  return true;
}

void UyvyToI420CudaConverter::DiscardPending() { impl_->pending.clear(); }

size_t UyvyToI420CudaConverter::pending_count() const {
  return impl_->pending.size();
}

size_t UyvyToI420CudaConverter::y_stride() const { return impl_->y_stride; }

size_t UyvyToI420CudaConverter::u_stride() const { return impl_->uv_stride; }

size_t UyvyToI420CudaConverter::v_stride() const { return impl_->uv_stride; }

}  // 命名空间 single
}  // 命名空间 rtc_camera
