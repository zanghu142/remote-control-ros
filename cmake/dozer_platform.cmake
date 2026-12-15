# 平台选择：让同一份源码同时支持 Jetson 与 RK3588/通用 Linux 构建。
#
#   cmake -DDOZER_TARGET_PLATFORM=auto     默认：按依赖自动探测
#   cmake -DDOZER_TARGET_PLATFORM=jetson   要求 JetPack（NVENC + CUDA），缺依赖直接报错
#   cmake -DDOZER_TARGET_PLATFORM=rk3588   Rockchip：GStreamer(MPP) 硬编 + libyuv，关闭 Jetson 专有
#   cmake -DDOZER_TARGET_PLATFORM=generic  其它 Linux：GStreamer 编码 + libyuv（有 CUDA 则启用）
#
# 显式指定平台时以平台为准（覆盖下面两个粒度开关）；auto 时会先按依赖探测，
# 若调用方用 -D 显式给了粒度开关则尊重调用方。
#
# 输出变量（调用作用域内）：
#   DOZER_ENABLE_JETSON_ENCODER  Jetson NVENC H.264 编码器
#   DOZER_ENABLE_CUDA_CAMERA     相机 YUV->I420 使用 CUDA（否则 libyuv CPU）
#   DOZER_JETSON_API_DIR         Jetson Multimedia API 根目录
#   DOZER_NVBUF_SURFACE_LIB / DOZER_NVBUF_TRANSFORM_LIB  Jetson nvbuf 库
#
# 注意：切换平台后建议清空构建目录（rm -rf build），避免沿用上一平台的缓存开关。

set(DOZER_TARGET_PLATFORM "auto" CACHE STRING
  "Target platform: auto | jetson | rk3588 | generic")
set_property(CACHE DOZER_TARGET_PLATFORM PROPERTY STRINGS
  auto jetson rk3588 generic)
set(DOZER_JETSON_API_DIR "/usr/src/jetson_multimedia_api" CACHE PATH
  "Jetson Multimedia API root directory")

function(dozer_select_platform)
  set(platform "${DOZER_TARGET_PLATFORM}")
  if("${platform}" STREQUAL "")
    set(platform "auto")
  endif()
  string(TOLOWER "${platform}" platform)
  set(valid_platforms auto jetson rk3588 generic)
  if(NOT platform IN_LIST valid_platforms)
    message(FATAL_ERROR
      "DOZER_TARGET_PLATFORM='${DOZER_TARGET_PLATFORM}' 无效。"
      " 可选值：auto | jetson | rk3588 | generic")
  endif()

  # ---- 依赖探测（与平台无关，始终做一次，供 auto 与报错信息使用） ----
  find_library(DOZER_NVBUF_SURFACE_LIB nvbufsurface PATH_SUFFIXES nvidia tegra)
  find_library(DOZER_NVBUF_TRANSFORM_LIB nvbufsurftransform PATH_SUFFIXES nvidia tegra)
  find_package(CUDAToolkit QUIET)

  set(jetson_nvenc_ready FALSE)
  if(EXISTS "${DOZER_JETSON_API_DIR}/include/NvVideoEncoder.h"
      AND DOZER_NVBUF_SURFACE_LIB
      AND DOZER_NVBUF_TRANSFORM_LIB)
    set(jetson_nvenc_ready TRUE)
  endif()

  # ---- 按平台决定两个能力开关 ----
  if(platform STREQUAL "jetson")
    if(NOT jetson_nvenc_ready OR NOT CUDAToolkit_FOUND)
      message(FATAL_ERROR
        "DOZER_TARGET_PLATFORM=jetson 需要 JetPack 环境，当前缺失："
        "\n  1) ${DOZER_JETSON_API_DIR}/include/NvVideoEncoder.h"
        "\n  2) libnvbufsurface / libnvbufsurftransform"
        "\n  3) CUDA Toolkit"
        "\n请在 Jetson Orin + JetPack 6 上构建，或改用"
        " -DDOZER_TARGET_PLATFORM=rk3588 / generic 构建通用版本。")
    endif()
    set(enable_jetson ON)
    set(enable_cuda ON)
  elseif(platform STREQUAL "rk3588")
    # RK3588 没有 CUDA/NVENC：编码走 GStreamer(MPP)，像素转换走 libyuv。
    set(enable_jetson OFF)
    set(enable_cuda OFF)
  elseif(platform STREQUAL "generic")
    set(enable_jetson OFF)
    if(CUDAToolkit_FOUND)
      set(enable_cuda ON)
    else()
      set(enable_cuda OFF)
    endif()
  else()
    # auto：优先尊重 -D 显式给出的粒度开关，否则用探测结果。
    set(enable_jetson "${jetson_nvenc_ready}")
    set(enable_cuda "${CUDAToolkit_FOUND}")
    if(DEFINED DOZER_ENABLE_JETSON_ENCODER)
      set(enable_jetson "${DOZER_ENABLE_JETSON_ENCODER}")
    endif()
    if(DEFINED DOZER_ENABLE_CUDA_CAMERA)
      set(enable_cuda "${DOZER_ENABLE_CUDA_CAMERA}")
    endif()
  endif()

  if(NOT enable_cuda)
    set(enable_cuda OFF)
  endif()
  if(NOT enable_jetson)
    set(enable_jetson OFF)
  endif()

  set(DOZER_ENABLE_JETSON_ENCODER "${enable_jetson}" PARENT_SCOPE)
  set(DOZER_ENABLE_CUDA_CAMERA "${enable_cuda}" PARENT_SCOPE)

  message(STATUS "dozer platform: ${platform}")
  message(STATUS "  Jetson NVENC encoder : ${enable_jetson}")
  message(STATUS "  CUDA camera convert  : ${enable_cuda}")
  if(NOT enable_jetson)
    message(STATUS "  H.264 encoder backend: GStreamer (v4l2h264enc / mpph264enc / x264enc)")
    message(STATUS "  Camera pixel convert : libyuv (CPU)")
  endif()
endfunction()