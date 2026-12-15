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
  # Rockchip RGA（2D 硬件加速）：相机格式转换 + 降采样可一次完成。
  find_library(DOZER_RGA_LIB rga)
  # 头文件位于 <prefix>/include/rga/im2d.h，需把 rga 子目录本身加入包含路径。
  find_path(DOZER_RGA_INCLUDE_DIR im2d.h PATH_SUFFIXES rga)

  set(jetson_nvenc_ready FALSE)
  if(EXISTS "${DOZER_JETSON_API_DIR}/include/NvVideoEncoder.h"
      AND DOZER_NVBUF_SURFACE_LIB
      AND DOZER_NVBUF_TRANSFORM_LIB)
    set(jetson_nvenc_ready TRUE)
  endif()

  # ---- 按平台给出各能力的默认值 ----
  # 三个开关都是 CACHE 变量：这里只设「默认值」，用户显式 -DDOZER_ENABLE_XXX=ON/OFF
  # 的取值优先（不会被平台覆盖），便于同一平台上做 A/B 对比。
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
    set(default_jetson ON)
    set(default_cuda ON)
    set(default_rga OFF)
  elseif(platform STREQUAL "rk3588")
    # RK3588 没有 CUDA/NVENC：编码走 GStreamer(MPP)，像素转换优先 RGA，否则 libyuv。
    set(default_jetson OFF)
    set(default_cuda OFF)
    if(DOZER_RGA_LIB AND DOZER_RGA_INCLUDE_DIR)
      set(default_rga ON)
    else()
      set(default_rga OFF)
    endif()
  elseif(platform STREQUAL "generic")
    set(default_jetson OFF)
    if(CUDAToolkit_FOUND)
      set(default_cuda ON)
    else()
      set(default_cuda OFF)
    endif()
    set(default_rga OFF)
  else()
    # auto：按依赖探测。
    set(default_jetson "${jetson_nvenc_ready}")
    set(default_cuda "${CUDAToolkit_FOUND}")
    if(DOZER_RGA_LIB AND DOZER_RGA_INCLUDE_DIR)
      set(default_rga ON)
    else()
      set(default_rga OFF)
    endif()
  endif()

  if(NOT default_cuda)
    set(default_cuda OFF)
  endif()
  if(NOT default_jetson)
    set(default_jetson OFF)
  endif()
  if(NOT default_rga)
    set(default_rga OFF)
  endif()

  # 用户显式传入的 -D 已经存在时不覆盖，保留其选择。
  if(NOT DEFINED DOZER_ENABLE_JETSON_ENCODER)
    set(DOZER_ENABLE_JETSON_ENCODER "${default_jetson}" CACHE BOOL
      "编译 Jetson NVENC H.264 编码器（需要 JetPack Multimedia API）")
  endif()
  if(NOT DEFINED DOZER_ENABLE_CUDA_CAMERA)
    set(DOZER_ENABLE_CUDA_CAMERA "${default_cuda}" CACHE BOOL
      "相机像素转换使用 CUDA（否则用 RGA 或 libyuv）")
  endif()
  if(NOT DEFINED DOZER_ENABLE_RGA_CAMERA)
    set(DOZER_ENABLE_RGA_CAMERA "${default_rga}" CACHE BOOL
      "相机像素转换使用 Rockchip RGA 硬件（需要 librga 与 /dev/rga）")
  endif()

  # 平台硬约束：RGA 与 CUDA/Jetson 编码器互斥（Jetson 无 RGA，Rockchip 无 CUDA）。
  if((DOZER_ENABLE_JETSON_ENCODER OR DOZER_ENABLE_CUDA_CAMERA)
      AND DOZER_ENABLE_RGA_CAMERA)
    message(WARNING
      "RGA 像素转换与 CUDA/Jetson 编码器互斥，已关闭 RGA（设为 OFF）。")
    set(DOZER_ENABLE_RGA_CAMERA OFF CACHE BOOL
      "相机像素转换使用 Rockchip RGA 硬件（需要 librga 与 /dev/rga）" FORCE)
  endif()

  set(enable_jetson "${DOZER_ENABLE_JETSON_ENCODER}")
  set(enable_cuda "${DOZER_ENABLE_CUDA_CAMERA}")
  set(enable_rga "${DOZER_ENABLE_RGA_CAMERA}")

  set(DOZER_ENABLE_JETSON_ENCODER "${enable_jetson}" PARENT_SCOPE)
  set(DOZER_ENABLE_CUDA_CAMERA "${enable_cuda}" PARENT_SCOPE)
  set(DOZER_ENABLE_RGA_CAMERA "${enable_rga}" PARENT_SCOPE)

  message(STATUS "dozer platform: ${platform}")
  message(STATUS "  Jetson NVENC encoder : ${enable_jetson}")
  message(STATUS "  CUDA camera convert  : ${enable_cuda}")
  message(STATUS "  RGA camera convert   : ${enable_rga}")
  if(NOT enable_jetson)
    message(STATUS "  H.264 encoder backend: GStreamer (v4l2h264enc / mpph264enc / x264enc)")
  endif()
endfunction()
