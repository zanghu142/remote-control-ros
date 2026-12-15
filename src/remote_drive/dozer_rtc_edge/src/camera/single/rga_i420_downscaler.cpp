// Rockchip RGA 硬件加速实现：格式转换 + 缩放一次完成。
//
// 为什么用 dma-heap 缓冲而不是直接传虚拟地址：
//   本板内存 7.7GB，RGA2 的 IOMMU 只有 32 位地址空间。malloc/mmap 得到的缓冲
//   一旦落在 4GB 以上，内核就会报 “RGA_MMU unsupported memory larger than 4G”
//   并映射失败（已实测）。因此源/目标都放在 /dev/dma_heap/system-dma32 分配的
//   dma-buf 上（保证 4GB 以下），用 fd 方式交给 RGA。
//
// 数据流：V4L2 帧 --memcpy--> dma32 源 --RGA--> dma32 目标 --memcpy--> 调用方
//   两次拷贝共约 4.5MB（1920x1080 UYVY + 640x360 I420），远小于原先 libyuv
//   的「全分辨率格式转换 + 二次缩放」的 CPU 开销。
//   进一步优化可用 VIDIOC_EXPBUF 把 V4L2 缓冲直接导出为 dma-buf 实现零拷贝，
//   已验证该路径在本机可行（RGA 可直接处理 V4L2 dma-buf）。

#include "rtc_camera/single/rga_i420_downscaler.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <linux/videodev2.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

#include "im2d.h"
#include "rga.h"

namespace rtc_camera {
namespace single {

namespace {

constexpr const char* kDmaHeapPath = "/dev/dma_heap/system-dma32";

bool IsSupportedPixelFormat(uint32_t pixel_format) {
  return pixel_format == V4L2_PIX_FMT_UYVY ||
         pixel_format == V4L2_PIX_FMT_YUYV ||
         pixel_format == V4L2_PIX_FMT_NV12;
}

int ToRgaFormat(uint32_t pixel_format) {
  switch (pixel_format) {
    case V4L2_PIX_FMT_UYVY:
      return RK_FORMAT_UYVY_422;
    case V4L2_PIX_FMT_YUYV:
      return RK_FORMAT_YUYV_422;
    case V4L2_PIX_FMT_NV12:
      return RK_FORMAT_YCbCr_420_SP;
    default:
      return RK_FORMAT_UNKNOWN;
  }
}

int BytesPerPixel(uint32_t pixel_format) {
  return pixel_format == V4L2_PIX_FMT_NV12 ? 1 : 2;
}

// 从 dma-heap 分配一块 4GB 以下的 dma-buf 并映射到用户态。
struct DmaBuffer {
  int fd = -1;
  void* addr = nullptr;
  size_t size = 0;

  bool Ensure(size_t wanted, std::string* error_message) {
    if (addr != nullptr && size >= wanted) {
      return true;
    }
    Release();
    const int heap_fd = open(kDmaHeapPath, O_RDWR);
    if (heap_fd < 0) {
      if (error_message != nullptr) {
        *error_message = std::string("open ") + kDmaHeapPath + " failed: " +
                         strerror(errno);
      }
      return false;
    }
    dma_heap_allocation_data data;
    memset(&data, 0, sizeof(data));
    data.len = wanted;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(heap_fd, DMA_HEAP_IOCTL_ALLOC, &data) < 0) {
      if (error_message != nullptr) {
        *error_message = std::string("dma-heap alloc failed: ") +
                         strerror(errno);
      }
      close(heap_fd);
      return false;
    }
    close(heap_fd);
    void* mapped = mmap(nullptr, wanted, PROT_READ | PROT_WRITE, MAP_SHARED,
                        data.fd, 0);
    if (mapped == MAP_FAILED) {
      if (error_message != nullptr) {
        *error_message = std::string("mmap dma-buf failed: ") +
                         strerror(errno);
      }
      close(data.fd);
      return false;
    }
    fd = data.fd;
    addr = mapped;
    size = wanted;
    return true;
  }

  void Release() {
    if (addr != nullptr) {
      munmap(addr, size);
      addr = nullptr;
    }
    if (fd >= 0) {
      close(fd);
      fd = -1;
    }
    size = 0;
  }
};

}  // namespace

struct RgaI420Downscaler::Impl {
  bool checked = false;
  bool supported = false;
  std::string reason;
  DmaBuffer src;
  DmaBuffer dst;
};

RgaI420Downscaler::RgaI420Downscaler() : impl_(new Impl()) {}

RgaI420Downscaler::~RgaI420Downscaler() {
  impl_->src.Release();
  impl_->dst.Release();
  delete impl_;
}

bool RgaI420Downscaler::Supported() const {
  if (!impl_->checked) {
    impl_->checked = true;
    FILE* device = fopen("/dev/rga", "rb");
    if (device != nullptr) {
      fclose(device);
      FILE* heap = fopen(kDmaHeapPath, "rb");
      if (heap != nullptr) {
        fclose(heap);
        impl_->supported = true;
      } else {
        impl_->supported = false;
        impl_->reason = std::string(kDmaHeapPath) + " not available";
      }
    } else {
      impl_->supported = false;
      impl_->reason = "/dev/rga not available";
    }
  }
  return impl_->supported;
}

bool RgaI420Downscaler::Convert(const uint8_t* src,
                                size_t src_size,
                                uint32_t pixel_format,
                                int src_width,
                                int src_height,
                                size_t src_stride_bytes,
                                uint8_t* dst,
                                int dst_width,
                                int dst_height,
                                std::string* error_message) {
  const auto fail = [error_message](const std::string& message) {
    if (error_message != nullptr) {
      *error_message = message;
    }
    return false;
  };

  if (!Supported()) {
    return fail("RGA is not available: " + impl_->reason);
  }
  if (src == nullptr || dst == nullptr) {
    return fail("RGA source or destination buffer is null");
  }
  const size_t minimum_src_stride =
      static_cast<size_t>(src_width) * BytesPerPixel(pixel_format);
  if (src_stride_bytes < minimum_src_stride) {
    return fail("RGA source stride is smaller than one row");
  }
  const size_t src_bytes =
      pixel_format == V4L2_PIX_FMT_NV12
          ? src_stride_bytes * static_cast<size_t>(src_height) * 3 / 2
          : src_stride_bytes * static_cast<size_t>(src_height);
  if (src_size < src_bytes) {
    return fail("RGA source buffer is smaller than one image");
  }

  if (!impl_->src.Ensure(src_bytes, error_message)) {
    return false;
  }
  // 相机帧 -> dma32 源缓冲（RGA 需要 4GB 以下可映射的物理内存）。
  std::memcpy(impl_->src.addr, src, src_bytes);
  // 之后与零拷贝路径共用同一段 RGA 处理逻辑。
  return ConvertFdToI420Locked(impl_->src.fd, pixel_format, src_width,
                               src_height, dst, dst_width, dst_height,
                               error_message);
}

bool RgaI420Downscaler::ConvertFromDmaBuf(int src_fd,
                                          uint32_t pixel_format,
                                          int src_width,
                                          int src_height,
                                          uint8_t* dst,
                                          int dst_width,
                                          int dst_height,
                                          std::string* error_message) {
  if (!Supported()) {
    if (error_message != nullptr) {
      *error_message = "RGA is not available: " + impl_->reason;
    }
    return false;
  }
  if (src_fd < 0) {
    if (error_message != nullptr) {
      *error_message = "RGA source dma-buf fd is invalid";
    }
    return false;
  }
  if (dst == nullptr) {
    if (error_message != nullptr) {
      *error_message = "RGA destination buffer is null";
    }
    return false;
  }
  // 零拷贝：RGA 直接读取相机 dma-buf，不做源拷贝。
  return ConvertFdToI420Locked(src_fd, pixel_format, src_width, src_height, dst,
                               dst_width, dst_height, error_message);
}

bool RgaI420Downscaler::ConvertFdToI420Locked(int src_fd,
                                              uint32_t pixel_format,
                                              int src_width,
                                              int src_height,
                                              uint8_t* dst,
                                              int dst_width,
                                              int dst_height,
                                              std::string* error_message) {
  const auto fail = [error_message](const std::string& message) {
    if (error_message != nullptr) {
      *error_message = message;
    }
    return false;
  };

  if (!IsSupportedPixelFormat(pixel_format)) {
    return fail("RGA does not support this camera pixel format");
  }
  if (src_width <= 0 || src_height <= 0 || dst_width <= 0 || dst_height <= 0) {
    return fail("RGA frame geometry is invalid");
  }
  const int rga_src_format = ToRgaFormat(pixel_format);
  if (rga_src_format == RK_FORMAT_UNKNOWN) {
    return fail("RGA pixel format mapping failed");
  }
  const size_t dst_bytes =
      static_cast<size_t>(dst_width) * static_cast<size_t>(dst_height) * 3 / 2;
  if (!impl_->dst.Ensure(dst_bytes, error_message)) {
    return false;
  }

  rga_buffer_t empty;
  memset(&empty, 0, sizeof(empty));
  rga_buffer_t rga_src = wrapbuffer_fd(src_fd, src_width, src_height,
                                       rga_src_format, src_width, src_height);
  rga_buffer_t rga_dst = wrapbuffer_fd(impl_->dst.fd, dst_width, dst_height,
                                       RK_FORMAT_YCbCr_420_P, dst_width,
                                       dst_height);
  im_rect src_rect = {0, 0, src_width, src_height};
  im_rect dst_rect = {0, 0, dst_width, dst_height};
  im_rect pat_rect = {0, 0, 0, 0};

  const IM_STATUS status =
      improcess(rga_src, rga_dst, empty, src_rect, dst_rect, pat_rect, IM_SYNC);
  if (status != IM_STATUS_SUCCESS) {
    return fail(std::string("RGA improcess failed: ") + imStrError(status));
  }

  // dma32 目标缓冲 -> 调用方 I420。
  std::memcpy(dst, impl_->dst.addr, dst_bytes);
  return true;
}

}  // 命名空间 single
}  // 命名空间 rtc_camera
