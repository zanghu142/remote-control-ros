#include "c_rtc.h"
#include "rtc_audio/audio_device.h"
#include "rtc_runtime/device_identity.h"
#include "rtc_console_options.h"
#include "device_slot_registry.h"
#include "video_composite_layout.h"
#include "video_detection_overlay.h"
#include "rtc_vehicle_protocol/vehicle_control_protocol.h"
#include "fused_detection_view.h"
#include "rtc_vision/view_control_protocol.h"
#include "video_view_state.h"
#include "video_fullscreen_state.h"
#include "vehicle_control_sender.h"
#include "vehicle_state_log_limiter.h"
#include "console_ui.h"
#include "stereo_fisheye.h"
#if defined(_WIN32)
#include "stereo_fisheye_renderer.h"
#endif

#include <imgui.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_sdl3.h>

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cfloat>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <dwmapi.h>
#elif defined(__linux__)
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace {

namespace ui = rtc_console::ui;
using rtc_console::NormalizedRect;

constexpr const char* kDataChannelLabel = "datachannel";
constexpr const char* kExternalAudioSource = "console_audio";
constexpr const char* kExternalVideoSource = "stereo";
constexpr const char* kSurroundFrontVideoSource = "surround_front";
constexpr const char* kSurroundRearVideoSource = "surround_rear";
constexpr const char* kSurroundLeftVideoSource = "surround_left";
constexpr const char* kSurroundRightVideoSource = "surround_right";
constexpr const char* kSurroundCameraNames[] = {"front", "rear", "left", "right"};
constexpr int kAutoOpenRetryMs = 3000;
constexpr int kNoRenderStatusIntervalMs = 5000;
constexpr uint64_t kVehicleDriveIntervalMs = 20;
constexpr float kVehicleThrottleStep = 0.05f;
constexpr float kGamepadAxisDeadzone = 0.25f;
constexpr float kGamepadTriggerThreshold = 0.45f;
constexpr uint64_t kGamepadThrottleRepeatMs = 160;
constexpr int kMainWindowWidth = 1280;
constexpr int kMainWindowHeight = 800;
constexpr int kMinimumWindowWidth = 760;
constexpr int kMinimumWindowHeight = 600;
constexpr float kPanelMargin = 16.0f;
constexpr float kPanelGap = 10.0f;
constexpr float kPreferredControlPanelHeight = 370.0f;
constexpr float kMinimumControlPanelHeight = 180.0f;
constexpr float kMinimumVideoPanelHeight = 180.0f;
constexpr float kVideoOverlayPadding = 8.0f;

volatile std::sig_atomic_t g_stop_requested = 0;

void HandleStopSignal(int) {
  g_stop_requested = 1;
}

struct VideoDelayStatsView {
  double network_ms = -1;
  double jitter_buffer_ms = -1;
  double decode_ms = -1;
  double estimated_receive_ms = -1;
};

struct NetStatsView {
  RtcSessionId session_id = 0;
  VideoDelayStatsView delay;
  bool input = false;
  std::string source_id;
  unsigned long bitrate_bps = 0;
  unsigned int width = 0;
  unsigned int height = 0;
  unsigned int fps = 0;
  unsigned int loss_rate = 0;
  unsigned int delay_ms = 0;
  unsigned int key_frame_count = 0;
  unsigned int fir_count = 0;
  unsigned int pli_count = 0;
  unsigned int nack_count = 0;
  std::string codec_name;
};

struct VideoFrameView {
  std::string stream_key;
  std::string source_id;
  RtcSessionId remote_sessionid = 0;
  RtcMediaSourceType source_type = RtcMediaSourceType::Rtc;
  size_t width = 0;
  size_t height = 0;
  size_t dimension = 0;
  uint64_t frame_seq = 0;
  std::vector<unsigned char> buffer;
};

struct VideoTextureView {
  GLuint texture = 0;
  int width = 0;
  int height = 0;
  uint64_t uploaded_frame_seq = 0;
#if defined(_WIN32)
  int uploaded_render_frame = -1;
#else
  bool uploaded_with_lr_interleave = false;
  std::vector<unsigned char> remapped_buffer;
#endif
};

namespace fused = dozer::perception::v1;

struct EdgeFeedbackView {
  uint64_t envelope_seq = 0;
  vts_rtc::vehicle::VehicleState state;
  std::chrono::steady_clock::time_point updated_at;
};

struct AudioDeviceChoice {
  bool enabled = false;
  uint32_t device_id = rtc_audio::kSystemDefaultDeviceId;
  std::string label;
};

struct UiLayout {
  ImVec2 viewport_pos;
  ImVec2 viewport_size;
  ImVec2 control_pos;
  ImVec2 control_size;
  ImVec2 video_pos;
  ImVec2 video_size;
};

UiLayout ComputeUiLayout(const ImGuiViewport& viewport) {
  UiLayout layout;
  layout.viewport_pos = viewport.WorkPos;
  layout.viewport_size = viewport.WorkSize;

  const float margin_x = std::min(
      kPanelMargin, std::max(0.0f, (layout.viewport_size.x - 1.0f) * 0.5f));
  const float margin_y = std::min(
      kPanelMargin,
      std::max(0.0f,
               (layout.viewport_size.y - kPanelGap - 2.0f) * 0.5f));
  const float panel_width =
      std::max(1.0f, layout.viewport_size.x - margin_x * 2.0f);
  const float available_height = std::max(
      2.0f, layout.viewport_size.y - margin_y * 2.0f - kPanelGap);
  float control_height = std::min(
      std::min(kPreferredControlPanelHeight, available_height * 0.38f),
      std::max(kMinimumControlPanelHeight,
               available_height - kMinimumVideoPanelHeight));
  control_height =
      std::min(control_height, std::max(1.0f, available_height - 1.0f));
  const float video_height = std::max(1.0f, available_height - control_height);

    layout.video_pos =
      ImVec2(layout.viewport_pos.x + margin_x, layout.viewport_pos.y + margin_y);
  layout.video_size = ImVec2(panel_width, video_height);
    layout.control_pos = ImVec2(layout.video_pos.x,
                  layout.video_pos.y + video_height + kPanelGap);
    layout.control_size = ImVec2(panel_width, control_height);
  return layout;
}

std::string MakeVideoStreamKey(RtcSessionId remote_sessionid,
                               const std::string& source_id) {
  std::ostringstream key;
  key << remote_sessionid << ":" << source_id;
  return key.str();
}

const char* VideoSourceIdForTile(rtc_console::VideoTileId tile) {
  switch (tile) {
    case rtc_console::VideoTileId::Stereo:
      return kExternalVideoSource;
    case rtc_console::VideoTileId::SurroundFront:
      return kSurroundFrontVideoSource;
    case rtc_console::VideoTileId::SurroundRear:
      return kSurroundRearVideoSource;
    case rtc_console::VideoTileId::SurroundLeft:
      return kSurroundLeftVideoSource;
    case rtc_console::VideoTileId::SurroundRight:
      return kSurroundRightVideoSource;
  }
  return "unknown";
}

bool VideoTileForSourceId(const std::string& source_id,
                          rtc_console::VideoTileId* tile) {
  if (tile == nullptr) {
    return false;
  }
  if (source_id == kExternalVideoSource) {
    *tile = rtc_console::VideoTileId::Stereo;
    return true;
  }
  if (source_id == kSurroundFrontVideoSource) {
    *tile = rtc_console::VideoTileId::SurroundFront;
    return true;
  }
  if (source_id == kSurroundRearVideoSource) {
    *tile = rtc_console::VideoTileId::SurroundRear;
    return true;
  }
  if (source_id == kSurroundLeftVideoSource) {
    *tile = rtc_console::VideoTileId::SurroundLeft;
    return true;
  }
  if (source_id == kSurroundRightVideoSource) {
    *tile = rtc_console::VideoTileId::SurroundRight;
    return true;
  }
  return false;
}

#if !defined(_WIN32)
size_t ScaleIndexNearest(size_t dst_index, size_t dst_count, size_t src_count) {
  if (src_count <= 1 || dst_count <= 1) {
    return 0;
  }

  const uint64_t numerator =
      static_cast<uint64_t>(dst_index) * static_cast<uint64_t>(src_count - 1);
  const uint64_t denominator = static_cast<uint64_t>(dst_count - 1);
  return static_cast<size_t>((numerator + denominator / 2) / denominator);
}

bool RasterizeFrameToRenderedHorizontalInterleave(
    const VideoFrameView& frame,
    size_t output_width,
    size_t output_height,
    std::vector<unsigned char>* output) {
  if (!output || output_width == 0 || output_height == 0 || frame.width < 2 ||
      (frame.width % 2) != 0 || frame.height == 0 || frame.dimension == 0) {
    return false;
  }

  const size_t frame_bytes = frame.width * frame.height * frame.dimension;
  if (frame.buffer.size() < frame_bytes) {
    return false;
  }

  const size_t half_width = frame.width / 2;
  const size_t pixel_bytes = frame.dimension;
  const size_t src_row_bytes = frame.width * pixel_bytes;
  const size_t dst_row_bytes = output_width * pixel_bytes;
  const size_t left_output_columns = (output_width + 1) / 2;
  const size_t right_output_columns = output_width / 2;
  output->resize(output_width * output_height * pixel_bytes);

  for (size_t y = 0; y < output_height; ++y) {
    const size_t src_y = ScaleIndexNearest(y, output_height, frame.height);
    const unsigned char* src_row = frame.buffer.data() + src_y * src_row_bytes;
    const unsigned char* left_row = src_row;
    const unsigned char* right_row = src_row + half_width * pixel_bytes;
    unsigned char* dst_row = output->data() + y * dst_row_bytes;

    for (size_t x = 0; x < output_width; ++x) {
      const bool use_left = (x % 2) == 0;
      const size_t half_index = x / 2;
      const size_t src_x = ScaleIndexNearest(
          half_index, use_left ? left_output_columns : right_output_columns,
          half_width);
      const unsigned char* src_pixel =
          (use_left ? left_row : right_row) + src_x * pixel_bytes;
      std::memcpy(dst_row + x * pixel_bytes, src_pixel, pixel_bytes);
    }
  }

  return true;
}

#endif

std::string JoinPath(const std::string& base, const std::string& leaf) {
  if (base.empty()) {
    return leaf;
  }
  if (base.back() == '/' || base.back() == '\\') {
    return base + leaf;
  }
#if defined(_WIN32)
  return base + "\\" + leaf;
#else
  return base + "/" + leaf;
#endif
}

bool FileExists(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return f.good();
}

std::string ExecutableDir() {
#if defined(_WIN32)
  char path[32768] = {0};
  const DWORD len = GetModuleFileNameA(nullptr, path, sizeof(path));
  if (len == 0 || len >= sizeof(path)) {
    return ".";
  }
  std::string s(path, len);
  const size_t pos = s.find_last_of("\\/");
  if (pos == std::string::npos) {
    return ".";
  }
  return s.substr(0, pos);
#else
  char path[4096] = {0};
  const ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
  if (len <= 0) {
    return ".";
  }
  path[len] = '\0';
  std::string s(path);
  const size_t pos = s.find_last_of('/');
  if (pos == std::string::npos) {
    return ".";
  }
  return s.substr(0, pos);
#endif
}

const char* ServerStateText(RtcServerConnectionState state) {
  switch (state) {
    case ServerConnecting:
      return "正在连接";
    case ServerConnected:
      return "已连接";
    case ServerLogined:
      return "已登录";
    case ServerDisconnected:
      return "已断开";
    case ServerReconnecting:
      return "正在重连";
    default:
      return "未知";
  }
}

const char* P2PStateText(RtcP2PState state) {
  switch (state) {
    case P2PNew:
      return "待连接";
    case P2PConnecting:
      return "正在连接";
    case P2PConnected:
      return "已连接";
    case P2PDisconnected:
      return "已断开";
    case P2PFailed:
      return "失败";
    case P2PClosed:
      return "已关闭";
    default:
      return "未知";
  }
}

const char* VehicleGearText(vts_rtc::vehicle::VehicleGear gear) {
  switch (gear) {
    case vts_rtc::vehicle::VehicleGear::Neutral:
      return "空档";
    case vts_rtc::vehicle::VehicleGear::Forward:
      return "前进";
    case vts_rtc::vehicle::VehicleGear::Reverse:
      return "倒车";
    default:
      return "未知";
  }
}

const char* DriveDirectionText(vts_rtc::vehicle::DriveDirection direction) {
  switch (direction) {
    case vts_rtc::vehicle::DriveDirection::Stop:
      return "停止";
    case vts_rtc::vehicle::DriveDirection::Forward:
      return "前进";
    case vts_rtc::vehicle::DriveDirection::Reverse:
      return "倒车";
    default:
      return "未知";
  }
}

const char* SteeringDirectionText(
    vts_rtc::vehicle::SteeringDirection direction) {
  switch (direction) {
    case vts_rtc::vehicle::SteeringDirection::Center:
      return "回中";
    case vts_rtc::vehicle::SteeringDirection::Left:
      return "左转";
    case vts_rtc::vehicle::SteeringDirection::Right:
      return "右转";
    default:
      return "未知";
  }
}

const char* DogActionText(vts_rtc::vehicle::DogActionType action) {
  switch (action) {
    case vts_rtc::vehicle::DogActionType::LateralLeft:
      return "lateral_left";
    case vts_rtc::vehicle::DogActionType::LateralRight:
      return "lateral_right";
    case vts_rtc::vehicle::DogActionType::LateralStop:
      return "lateral_stop";
    case vts_rtc::vehicle::DogActionType::Stand:
      return "stand";
    case vts_rtc::vehicle::DogActionType::LieDown:
      return "lie_down";
    case vts_rtc::vehicle::DogActionType::Unknown:
    default:
      return "未知";
  }
}

const char* VehicleErrorCodeText(
    vts_rtc::vehicle::VehicleErrorCode error_code) {
  switch (error_code) {
    case vts_rtc::vehicle::VehicleErrorCode::None:
      return "none";
    case vts_rtc::vehicle::VehicleErrorCode::InvalidArgument:
      return "invalid_argument";
    case vts_rtc::vehicle::VehicleErrorCode::InvalidState:
      return "invalid_state";
    case vts_rtc::vehicle::VehicleErrorCode::Internal:
      return "internal";
    default:
      return "unknown";
  }
}

uint64_t SteadyTimeMs() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

class SDLOpenGLWindow {
 public:
  bool Init(const char* title, int width, int height) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
      return false;
    }
    initialized_ = true;

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    window_ = SDL_CreateWindow(title, width, height,
                               SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!window_) {
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
      initialized_ = false;
      return false;
    }

#if defined(_WIN32)
    HWND native_window = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (native_window) {
      // Windows 11 的原生外框也使用直角；旧系统不支持此属性时沿用原有外框。
      constexpr DWORD kWindowCornerPreference = 33;
      const DWORD corner_preference = 1;
      DwmSetWindowAttribute(native_window, kWindowCornerPreference,
          &corner_preference, sizeof(corner_preference));
    }
#endif
    SDL_SetWindowMinimumSize(window_, kMinimumWindowWidth,
                             kMinimumWindowHeight);
    gl_context_ = SDL_GL_CreateContext(window_);
    if (!gl_context_) {
      SDL_DestroyWindow(window_);
      window_ = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
      initialized_ = false;
      return false;
    }

    if (!SDL_GL_MakeCurrent(window_, gl_context_)) {
      SDL_GL_DestroyContext(gl_context_);
      gl_context_ = nullptr;
      SDL_DestroyWindow(window_);
      window_ = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
      initialized_ = false;
      return false;
    }
    SDL_GL_SetSwapInterval(1);

    width_ = width;
    height_ = height;
    return true;
  }

  void Shutdown() {
    if (gl_context_) {
      SDL_GL_DestroyContext(gl_context_);
      gl_context_ = nullptr;
    }
    if (window_) {
      SDL_DestroyWindow(window_);
      window_ = nullptr;
    }
    if (initialized_) {
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
      initialized_ = false;
    }
  }

  void PumpEvents(ImGuiIO& /*io*/, bool* should_close) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_EVENT_TEXT_INPUT ||
          event.type == SDL_EVENT_TEXT_EDITING ||
          event.type == SDL_EVENT_TEXT_EDITING_CANDIDATES) {
        continue;
      }
      ImGui_ImplSDL3_ProcessEvent(&event);
      if (event.type == SDL_EVENT_QUIT) {
        *should_close = true;
      } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                 event.window.windowID == SDL_GetWindowID(window_)) {
        *should_close = true;
      }
    }
    SDL_GetWindowSize(window_, &width_, &height_);
  }

  void SwapBuffers() { SDL_GL_SwapWindow(window_); }

  bool SetFullscreen(bool fullscreen) {
    if (!window_) {
      return false;
    }
    if (!SDL_SetWindowFullscreen(window_, fullscreen)) {
      return false;
    }
    return SDL_SyncWindow(window_);
  }

  bool IsFullscreen() const {
    if (!window_) {
      return false;
    }
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
  }

  int width() const { return width_; }
  int height() const { return height_; }
  SDL_Window* window() const { return window_; }
  SDL_GLContext gl_context() const { return gl_context_; }

 private:
  SDL_Window* window_ = nullptr;
  SDL_GLContext gl_context_ = nullptr;
  bool initialized_ = false;
  int width_ = 0;
  int height_ = 0;
};

class RtcConsoleApp {
 public:
  explicit RtcConsoleApp(const rtc_console::AppOptions& options)
      : options_(options) {
    instance_ = this;
    std::memset(open_room_id_, 0, sizeof(open_room_id_));

    std::snprintf(open_room_id_, sizeof(open_room_id_), "%s",
                  options_.room_id.c_str());
  }

  ~RtcConsoleApp() {
    StopMediaFeed();
    remote_audio_player_.Stop();
    DestroyRtc();
    FreeMediaBuffers();
    instance_ = nullptr;
  }

  bool Init() {
    ResolveAssetPaths();
    const rtc_console::AppConfig config =
        rtc_console::LoadConfig(rtc_cfg_path_);
    saved_settings_ = config;
    settings_draft_ = config;
#if defined(_WIN32)
    if (!options_.no_render) {
      const auto calibration_path = [](const std::string& reference) {
        const bool absolute = !reference.empty() &&
            (reference[0] == '/' || reference[0] == '\\' ||
             (reference.size() > 1 && reference[1] == ':'));
        return absolute ? reference : JoinPath(ExecutableDir(), reference);
      };
      const auto& reference = config.stereo_fisheye_calibration;
      try {
        fisheye_calibration_ = std::make_unique<rtc_console::StereoFisheyeCalibration>(
            rtc_console::LoadStereoFisheyeCalibration(calibration_path(reference)));
        render_fisheye_ = config.stereo_fisheye_enabled;
        AppendLog(std::string("双目鱼眼标定已加载：") + reference);
        const auto& crop = fisheye_calibration_->valid_crop;
        AppendLog("鱼眼黑边裁剪：左右眼共用中心 " +
            std::to_string(static_cast<int>(std::lround((crop[2] - crop[0]) * 100))) +
            "% 画幅，保持宽高比");
      } catch (const std::exception& error) {
        AppendLog(std::string("双目鱼眼矫正不可用：") + error.what());
      }
      for (const auto& entry : config.surround_fisheye_calibrations) {
        try {
          auto calibration = std::make_unique<rtc_console::StereoFisheyeCalibration>(
              rtc_console::LoadSingleFisheyeCalibration(calibration_path(entry.second)));
          const auto& crop = calibration->valid_crop;
          AppendLog(std::string("环视鱼眼标定已加载：") + entry.first + "，文件=" +
              calibration_path(entry.second) + "，标定尺寸=" +
              std::to_string(calibration->width) + "x" + std::to_string(calibration->height) + "，中心保留 " +
              std::to_string(static_cast<int>(std::lround((crop[2] - crop[0]) * 100))) + "%");
          surround_fisheye_calibrations_.emplace(entry.first, std::move(calibration));
        } catch (const std::exception& error) {
          AppendLog("环视 " + entry.first + " 鱼眼矫正不可用：" + error.what());
        }
      }
      render_surround_fisheye_ = config.surround_fisheye_enabled &&
          !surround_fisheye_calibrations_.empty();
    }
#endif
    if (!options_.room_id_from_command_line) {
      options_.room_id = config.room_id;
      std::snprintf(open_room_id_, sizeof(open_room_id_), "%s",
                    options_.room_id.c_str());
    }
    auto_open_room_ = config.auto_open_room;
    for (const auto& action : config.key_bindings) {
      for (const auto& name : action.second) {
        ImGuiKey resolved = ImGuiKey_None;
        for (int key = ImGuiKey_Tab; key < ImGuiKey_COUNT; ++key) {
          if (name == ImGui::GetKeyName(static_cast<ImGuiKey>(key))) {
            resolved = static_cast<ImGuiKey>(key);
            break;
          }
        }
        if (resolved == ImGuiKey_None) {
          throw std::runtime_error("unsupported console key: " + name);
        }
        key_bindings_[action.first].push_back(resolved);
      }
    }
    steering_wheel_range_deg_ = config.steering_wheel_range_deg;
    device_slots_.Configure(config.device_slots);
    AppendLog(std::string("目标房间：") + options_.room_id);
    AppendLog(std::string("自动创建房间：") +
              (auto_open_room_ ? "开启" : "关闭"));
    if (!InitRtc()) {
      return false;
    }
    return true;
  }

  void Run() {
    if (options_.no_render) {
      RunWithoutRenderer();
      return;
    }

    SDLOpenGLWindow window;
    if (!window.Init("控制台", kMainWindowWidth,
                     kMainWindowHeight)) {
      AppendLog("SDLOpenGLWindow init failed");
      return;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const char* font_paths[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/simhei.ttf"};
    bool chinese_font_loaded = false;
    for (const char* font_path : font_paths) {
      SDL_IOStream* font_file = SDL_IOFromFile(font_path, "rb");
      if (!font_file) {
        continue;
      }
      SDL_CloseIO(font_file);
      if (ImFont* font = io.Fonts->AddFontFromFileTTF(font_path, 18.0f)) {
        io.FontDefault = font;
        chinese_font_loaded = true;
        break;
      }
    }
    if (!chinese_font_loaded) {
      AppendLog("未找到中文字体，请安装 Noto CJK 或文泉驿字体后重启控制台");
    }
    ApplyConsoleStyle();

    if (!ImGui_ImplSDL3_InitForOpenGL(window.window(), window.gl_context())) {
      AppendLog("ImGui_ImplSDL3_InitForOpenGL failed");
      ImGui::DestroyContext();
      window.Shutdown();
      return;
    }
    if (!ImGui_ImplOpenGL3_Init("#version 130")) {
      AppendLog("ImGui_ImplOpenGL3_Init failed");
      ImGui_ImplSDL3_Shutdown();
      ImGui::DestroyContext();
      window.Shutdown();
      return;
    }

    bool should_close = false;
    auto last_tick = std::chrono::steady_clock::now();
    ui_window_ = &window;

    while (!should_close) {
      const auto now = std::chrono::steady_clock::now();
      MaybeOpenConfiguredRoom(now);
      float delta = std::chrono::duration<float>(now - last_tick).count();
      last_tick = now;
      if (delta <= 0.0f) {
        delta = 1.0f / 60.0f;
      }

      window.PumpEvents(io, &should_close);
      CheckAudioPlayback(now);

      io.DisplaySize = ImVec2(static_cast<float>(window.width()),
                              static_cast<float>(window.height()));
      io.DeltaTime = delta;

      ImGui_ImplSDL3_NewFrame();
      ImGui_ImplOpenGL3_NewFrame();
      ImGui::NewFrame();

#if defined(_WIN32)
      fisheye_renderer_.BeginFrame();
      if ((render_fisheye_ || render_surround_fisheye_) && !fisheye_renderer_.Error().empty()) {
        render_fisheye_ = false;
        render_surround_fisheye_ = false;
        AppendLog(std::string("鱼眼矫正已关闭，GPU 初始化失败：") + fisheye_renderer_.Error());
      }
#endif

      DrawUi();
      TickVehicleControl(SteadyTimeMs());

      ImGui::Render();
      glViewport(0, 0, window.width(), window.height());
      glClearColor(0.045f, 0.063f, 0.086f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
      window.SwapBuffers();

      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    ReleaseVideoTextures();
#if defined(_WIN32)
    fisheye_renderer_.Shutdown();
#endif
    ui_window_ = nullptr;
    CloseGamepad();
    ImGui_ImplSDL3_Shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    window.Shutdown();
  }

 private:
  void RunWithoutRenderer() {
    g_stop_requested = 0;
    std::signal(SIGINT, HandleStopSignal);
    std::signal(SIGTERM, HandleStopSignal);
    AppendLog(std::string("No-render mode started; room=") + options_.room_id);
    auto next_status_at = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(
                              kNoRenderStatusIntervalMs);

    while (!g_stop_requested) {
      const auto now = std::chrono::steady_clock::now();
      MaybeOpenConfiguredRoom(now);
      if (now >= next_status_at) {
        AppendNoRenderStatus();
        next_status_at = now +
                         std::chrono::milliseconds(
                             kNoRenderStatusIntervalMs);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    AppendLog("No-render mode stopped");
  }

  void AppendNoRenderStatus() {
    std::ostringstream oss;
    oss << "No-render status: server=" << ServerStateText(server_state_.load())
        << " room_opened=" << (auto_room_opened_.load() ? "yes" : "no")
        << " recv_video=" << remote_video_frames_.load()
        << " recv_audio=" << remote_audio_frames_.load();
    AppendLog(oss.str());
  }

  void MaybeOpenConfiguredRoom(std::chrono::steady_clock::time_point now) {
    if (!auto_open_room_ || server_state_.load() != ServerLogined ||
        auto_room_opened_.load()) {
      return;
    }
    if (last_auto_open_attempt_.time_since_epoch().count() != 0 &&
        now - last_auto_open_attempt_ <
            std::chrono::milliseconds(kAutoOpenRetryMs)) {
      return;
    }

    last_auto_open_attempt_ = now;
    EnsureAudioSource();
    const RtcErrorCode code =
        RtcOpenRoom(const_cast<char*>(options_.room_id.c_str()),
                    RtcRoomType::VideoBroadcasting, false);
    AppendLogWithCode("RtcOpenRoom(auto)", code);
    if (code == RtcErrorCode::OK ||
        code == RtcErrorCode::AgentAlreadyInRoom) {
      auto_room_opened_.store(true);
    }
  }

  bool InitRtc() {
    RtcInitParams params;
    std::memset(&params, 0, sizeof(params));
    params.config_filepath = rtc_cfg_path_.c_str();
    params.room_handler = &RtcConsoleApp::OnRoom;
    params.P2P_state_handler = &RtcConsoleApp::OnP2PState;
    params.datachannel_state_handler = &RtcConsoleApp::OnDataChannelState;
    params.serverconnection_state_handler = &RtcConsoleApp::OnServerConnectionState;
    params.recv_msg_handler = &RtcConsoleApp::OnRecvMessage;
    params.recv_audioframe_handler = &RtcConsoleApp::OnRecvAudioFrame;
    params.recv_frame_handler = &RtcConsoleApp::OnRecvFrame;
    params.channel_network_stats_handler = &RtcConsoleApp::OnChannelNetworkStats;

    const RtcErrorCode init_code = RtcInitAgentV2(params);
    if (init_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcInitAgentV2", init_code);
      return false;
    }
    AppendLog("RtcInitAgentV2 success");
  #if defined(DOZER_RTC_HAS_VIDEO_DELAY_STATS)
    RtcSetVideoDelayStatsHandlerV1(&RtcConsoleApp::OnVideoDelayStats);
  #endif

    const RtcErrorCode dc_code =
        RtcAddDataChannel(kDataChannelLabel, RtcPriorityType::High, true, -1);
    if (dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(datachannel)", dc_code);
      return false;
    }
    AppendLog("RtcAddDataChannel(datachannel) success");

    const RtcErrorCode vision_dc_code = RtcAddDataChannel(
        fused::kFusedDetectionChannel, RtcPriorityType::Medium,
        false, 0);
    if (vision_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(perception.fused.v1)", vision_dc_code);
      return false;
    }

    const RtcErrorCode vehicle_control_dc_code = RtcAddDataChannel(
        vts_rtc::vehicle::kVehicleControlChannelLabel, RtcPriorityType::High,
        false, 0);
    if (vehicle_control_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(vehicle.control.v1)",
                        vehicle_control_dc_code);
      return false;
    }
    AppendLog("RtcAddDataChannel(vehicle.control.v1) success");

    const RtcErrorCode vehicle_event_dc_code = RtcAddDataChannel(
        vts_rtc::vehicle::kVehicleEventChannelLabel, RtcPriorityType::High,
        true, -1);
    if (vehicle_event_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(vehicle.event.v1)",
                        vehicle_event_dc_code);
      return false;
    }
    AppendLog("RtcAddDataChannel(vehicle.event.v1) success");

    const RtcErrorCode vehicle_state_dc_code = RtcAddDataChannel(
        vts_rtc::vehicle::kVehicleStateChannelLabel, RtcPriorityType::Medium,
        false, 0);
    if (vehicle_state_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(vehicle.state.v1)",
                        vehicle_state_dc_code);
      return false;
    }
    AppendLog("RtcAddDataChannel(vehicle.state.v1) success");

    const RtcErrorCode video_view_control_dc_code = RtcAddDataChannel(
        vts_rtc::vision::kVideoViewControlChannelLabel, RtcPriorityType::High,
        true, -1);
    if (video_view_control_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(video.view_control.v1)",
                        video_view_control_dc_code);
      return false;
    }
    AppendLog("RtcAddDataChannel(video.view_control.v1) success");

    const auto identity_dc_code = RtcAddDataChannel(
        rtc_runtime::kDeviceIdentityChannelLabel, RtcPriorityType::Medium,
        true, -1);
    if (identity_dc_code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcAddDataChannel(device.identity.v1)",
                        identity_dc_code);
      return false;
    }

    rtc_inited_ = true;
    if (!options_.no_render) {
      LoadVideoSourceList();
      LoadAudioDeviceLists();
      ApplyAudioOutputSelection();
    }
    return true;
  }

  void DestroyRtc() {
    if (rtc_inited_) {
      RtcDestoryAgent();
      rtc_inited_ = false;
    }
  }

  void ResolveAssetPaths() {
    const std::string exe_dir = ExecutableDir();
    std::vector<std::string> base_candidates;
    base_candidates.push_back(".");

    std::string current = exe_dir;
    for (int i = 0; i < 5; ++i) {
      base_candidates.push_back(current);
      current = JoinPath(current, "..");
    }

    rtc_cfg_path_ = options_.config_path.empty()
      ? JoinPath(exe_dir, "rtc.cfg") : options_.config_path;
    yuv_path_ = FindAsset("zjlabs.yuv", "test_data", base_candidates);

    AppendLog(std::string("rtc.cfg: ") + rtc_cfg_path_);
    AppendLog(std::string("zjlabs.yuv: ") + yuv_path_);
  }

  std::string FindAsset(const std::string& name,
                        const std::string& directory,
                        const std::vector<std::string>& base_candidates) {
    for (const std::string& base : base_candidates) {
      if (base.empty()) {
        continue;
      }

      const std::string candidate_direct = JoinPath(base, name);
      if (FileExists(candidate_direct)) {
        return candidate_direct;
      }

      const std::string candidate_in_directory =
          JoinPath(JoinPath(base, directory), name);
      if (FileExists(candidate_in_directory)) {
        return candidate_in_directory;
      }
    }
    return name;
  }

  void LoadVideoSourceList() {
    video_sources_.clear();
    video_sources_.push_back("本地 YUV420p");

    RtcVideoDevices devices = nullptr;
    size_t count = 0;
    const RtcErrorCode code = RtcGetVideoDevices(&devices, &count);
    if (code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcGetVideoDevices", code);
      return;
    }

    for (size_t i = 0; i < count; ++i) {
      const char* name = devices[i].device_name ? devices[i].device_name : "(unknown)";
      video_sources_.push_back(name);
    }
    RtcDestoryVideoDevices(devices, count);

    if (selected_video_source_ >= static_cast<int>(video_sources_.size())) {
      selected_video_source_ = 0;
    }
  }

  void LoadAudioDeviceLists() {
    LoadAudioDeviceList(true, &audio_input_choices_,
                        &selected_audio_input_);
    LoadAudioDeviceList(false, &audio_output_choices_,
                        &selected_audio_output_);
  }

  void LoadAudioDeviceList(bool capture,
                           std::vector<AudioDeviceChoice>* choices,
                           int* selected_index) {
    if (choices == nullptr || selected_index == nullptr) {
      return;
    }
    bool selected_enabled = choices->empty() ? *selected_index > 0 : false;
    uint32_t selected_device_id = rtc_audio::kSystemDefaultDeviceId;
    std::string selected_label;
    if (*selected_index >= 0 &&
        *selected_index < static_cast<int>(choices->size())) {
      selected_enabled = (*choices)[*selected_index].enabled;
      selected_device_id = (*choices)[*selected_index].device_id;
      selected_label = (*choices)[*selected_index].label;
    }

    choices->clear();
    AudioDeviceChoice disabled;
    disabled.label = "已禁用";
    choices->push_back(disabled);
    AudioDeviceChoice system_default;
    system_default.enabled = true;
    system_default.label = "系统默认设备";
    choices->push_back(system_default);

    std::vector<rtc_audio::AudioDeviceInfo> devices;
    std::string error_message;
    const bool enumerated =
        capture ? rtc_audio::EnumerateCaptureDevices(&devices, &error_message)
                : rtc_audio::EnumeratePlaybackDevices(&devices,
                                                      &error_message);
    if (!enumerated) {
      AppendLog(error_message);
    } else {
      for (const rtc_audio::AudioDeviceInfo& device : devices) {
        AudioDeviceChoice choice;
        choice.enabled = true;
        choice.device_id = device.id;
        choice.label = device.name;
        choices->push_back(choice);
      }
    }

    *selected_index = selected_enabled ? 1 : 0;
    if (selected_enabled &&
        selected_device_id != rtc_audio::kSystemDefaultDeviceId) {
      bool restored = false;
      for (size_t i = 2; i < choices->size(); ++i) {
        if ((*choices)[i].device_id == selected_device_id) {
          *selected_index = static_cast<int>(i);
          restored = true;
          break;
        }
      }
      if (!restored && !selected_label.empty()) {
        for (size_t i = 2; i < choices->size(); ++i) {
          if ((*choices)[i].label == selected_label) {
            *selected_index = static_cast<int>(i);
            break;
          }
        }
      }
    }
  }

  bool DrawAudioDeviceCombo(const char* id,
                            const std::vector<AudioDeviceChoice>& choices,
                            int* selected_index) {
    if (selected_index == nullptr || choices.empty()) {
      return false;
    }
    if (*selected_index < 0 ||
        *selected_index >= static_cast<int>(choices.size())) {
      *selected_index = 0;
    }
    bool changed = false;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo(id, choices[*selected_index].label.c_str())) {
      for (int i = 0; i < static_cast<int>(choices.size()); ++i) {
        const bool selected = i == *selected_index;
        ImGui::PushID(i);
        if (ImGui::Selectable(choices[i].label.c_str(), selected)) {
          *selected_index = i;
          changed = true;
        }
        if (selected) {
          ImGui::SetItemDefaultFocus();
        }
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
    return changed;
  }

  static void ApplyConsoleStyle() {
    ui::ApplyStyle();
  }

  std::string ActionKeyLabel(const char* action) const {
    const auto found = key_bindings_.find(action);
    return found == key_bindings_.end() || found->second.empty()
        ? "--" : ImGui::GetKeyName(found->second.front());
  }

  void DrawUi() {
    ApplyPendingUiActions();
    ImGuiViewport content_viewport = *ImGui::GetMainViewport();
    if (fullscreen_video_.active()) {
      UpdateVehicleInputFromKeyboard();
      MergeVehicleInputs();
      if (fullscreen_video_.mode() == rtc_console::VideoFullscreenState::Mode::Monitor) {
        UiLayout layout;
        layout.video_pos = content_viewport.Pos;
        layout.video_size = content_viewport.Size;
        DrawVideoPanel(layout, true);
      } else {
        DrawFullscreenVideoOverlay();
      }
      return;
    }
    const float header_height = 60.0f;
    const ImVec2 workspace_pos = content_viewport.WorkPos;
    const ImVec2 workspace_size = content_viewport.WorkSize;
    const bool compact = workspace_size.x < 960;
    const char* pages[] = {"驾驶监看", "连接与设备", "诊断", "设置"};
    const int previous_page = active_page_;
    const ImGuiWindowFlags navigation_flags = ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    const auto server_state = server_state_.load();
    const ImVec4 server_color = server_state == ServerLogined ? ui::Accent()
        : server_state == ServerConnecting || server_state == ServerReconnecting
            ? ui::Warning() : ui::Muted();
    ImGui::SetNextWindowPos(workspace_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(workspace_size.x, header_height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 12));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::Surface());
    ImGui::Begin("##ConsoleHeader", nullptr, navigation_flags);
    const ImVec2 logo = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(logo, ImVec2(logo.x + 32, logo.y + 32),
        IM_COL32(35, 127, 112, 255));
    ui::Icon(draw, ImVec2(logo.x + 8, logo.y + 8), 0, IM_COL32(218, 255, 245, 255));
    ImGui::Dummy(ImVec2(32, 32));
    if (!compact) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("控制台");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("当前房间：%s", options_.room_id.c_str());
    }
    ImGui::SameLine(compact ? 68 : 196);
    for (int page = 0; page < 4; ++page) {
      if (page > 0) ImGui::SameLine();
      if (ui::PageTab(pages[page], active_page_ == page)) active_page_ = page;
    }
    const float nav_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + 16;
    const float badge_width = ImGui::CalcTextSize(ServerStateText(server_state)).x + 30;
    ImGui::SameLine(std::max(nav_end, workspace_size.x - badge_width - 16));
    ui::Badge(ServerStateText(server_state), server_color);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (previous_page == 0 && active_page_ != 0) {
      gamepad_dog_actions_.StopForDisconnect(
          [this](vts_rtc::vehicle::DogActionType action, float speed, bool log_success) {
            return SendVehicleDogAction(action, speed, log_success);
          });
      SetVehicleEmergencyStop();
      SendVehicleDriveCommand(true);
      ClearVehicleInput();
      vehicle_control_enabled_ = false;
      CloseFullscreenVideo();
    }
    content_viewport.WorkPos.y += header_height;
    content_viewport.WorkSize.y = std::max(1.0f, workspace_size.y - header_height);
    UiLayout layout = ComputeUiLayout(content_viewport);
    if (active_page_ == 0) {
      UpdateVehicleInputFromKeyboard();
      MergeVehicleInputs();
      layout.video_size.y = std::max(1.0f, layout.viewport_size.y - 2 * kPanelMargin);
      DrawVideoPanel(layout);
      DrawFullscreenVideoOverlay();
    } else if (active_page_ == 1) {
      layout.control_pos = layout.video_pos;
      layout.control_size = ImVec2(layout.video_size.x, std::max(1.0f, layout.viewport_size.y - 2 * kPanelMargin));
      DrawControlPanel(layout);
    } else if (active_page_ == 3) {
      DrawSettings(content_viewport);
    } else {
      layout.control_pos = layout.video_pos;
      layout.control_size = ImVec2(layout.video_size.x, std::max(1.0f, layout.viewport_size.y - 2 * kPanelMargin));
      const float settings_height = 64.0f;
      ImGui::SetNextWindowPos(layout.control_pos, ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(layout.control_size.x, settings_height), ImGuiCond_Always);
      ImGui::Begin("##DebugSettings", nullptr, navigation_flags);
      ImGui::BeginGroup();
      ui::Heading("诊断");
      ImGui::EndGroup();
      ImGui::SameLine(std::max(ImGui::GetCursorPosX(), layout.control_size.x - 232));
      ImGui::Checkbox("视频调试信息", &video_debug_enabled_);
      ImGui::End();
      layout.control_pos.y += settings_height + kPanelGap;
      layout.control_size.y = std::max(1.0f, layout.control_size.y - settings_height - kPanelGap);
      const float bottom = DrawNetStatsHint(layout);
      DrawEventLogHint(layout, bottom + kPanelGap);
    }
  }

  static bool SettingsText(const char* label, std::string* value,
                           ImGuiInputTextFlags flags = 0) {
    std::vector<char> buffer(std::max<size_t>(4096, value->size() + 1024), '\0');
    std::copy(value->begin(), value->end(), buffer.begin());
    if (!ImGui::InputText(label, buffer.data(), buffer.size(), flags)) return false;
    *value = buffer.data();
    return true;
  }

  template <typename DrawControl>
  static void SettingsField(const char* label, DrawControl draw_control) {
    ImGui::PushID(label);
    ImGui::TextDisabled("%s", label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    draw_control();
    ImGui::Spacing();
    ImGui::PopID();
  }

  static void DrawRtcSetting(const std::string& label, nlohmann::json* value) {
    ImGui::PushID(label.c_str());
    if (!value->is_structured() && !value->is_boolean()) {
      ImGui::TextDisabled("%s", ui::SettingLabel(label));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("配置字段：%s", label.c_str());
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (value->is_boolean()) {
      bool enabled = value->get<bool>();
      if (ImGui::Checkbox(ui::SettingLabel(label), &enabled)) *value = enabled;
    } else if (value->is_string()) {
      auto text = value->get<std::string>();
      if (SettingsText("##value", &text,
          label == "credential" ? ImGuiInputTextFlags_Password : 0)) *value = text;
    } else if (value->is_number_integer()) {
      int64_t number = value->get<int64_t>();
      if (ImGui::InputScalar("##value", ImGuiDataType_S64, &number)) *value = number;
    } else if (value->is_number_float()) {
      double number = value->get<double>();
      if (ImGui::InputDouble("##value", &number)) *value = number;
    } else if (value->is_structured()) {
      if (ImGui::TreeNodeEx(ui::SettingLabel(label), ImGuiTreeNodeFlags_DefaultOpen)) {
        if (value->is_object()) {
          for (auto entry = value->begin(); entry != value->end(); ++entry) {
            DrawRtcSetting(entry.key(), &entry.value());
          }
        } else {
          int remove_index = -1;
          for (size_t index = 0; index < value->size(); ++index) {
            DrawRtcSetting(std::to_string(index + 1), &value->at(index));
            if (label == "ice_servers" || label == "urls") {
              ImGui::PushID(static_cast<int>(index));
              if (ImGui::SmallButton("移除")) remove_index = static_cast<int>(index);
              ImGui::PopID();
            }
          }
          if (remove_index >= 0) value->erase(value->begin() + remove_index);
          if (label == "ice_servers" && ImGui::SmallButton("添加 ICE 服务器")) {
            value->push_back({{"urls", nlohmann::json::array({"stun:"})},
                              {"username", ""}, {"credential", ""}});
          }
          if (label == "urls" && ImGui::SmallButton("添加地址")) value->push_back("");
        }
        ImGui::TreePop();
      }
    } else {
      ImGui::Text("%s：空值", ui::SettingLabel(label));
    }
    ImGui::PopID();
  }

  void DrawSettings(const ImGuiViewport& viewport) {
    const int previous_category = settings_category_;
    const char* categories[] = {"常规", "设备", "转向", "快捷键", "网络与 RTC"};
    ImGui::SetNextWindowPos(ImVec2(viewport.WorkPos.x + kPanelMargin,
        viewport.WorkPos.y + kPanelMargin), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(viewport.WorkSize.x - 2 * kPanelMargin,
        viewport.WorkSize.y - 2 * kPanelMargin), ImGuiCond_Always);
    ImGui::Begin("设置", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ui::Heading("设置");
    const float footer_height = ImGui::GetFrameHeightWithSpacing() + 10.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("SettingsWorkspace", ImVec2(0, -footer_height), false);
    for (int category = 0; category < static_cast<int>(std::size(categories)); ++category) {
      if (category > 0) ImGui::SameLine();
      if (ui::PageTab(categories[category], settings_category_ == category)) {
        settings_category_ = category;
      }
    }
    ImGui::PopStyleColor();
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
        ImVec2(FLT_MAX, ImGui::GetContentRegionAvail().y));
    ImGui::BeginChild("SettingsFields",
        ImVec2(std::min(880.0f, ImGui::GetContentRegionAvail().x), 0),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    if (previous_category != settings_category_) ImGui::SetScrollY(0);
    ImGui::PushItemWidth(std::min(720.0f, ImGui::GetContentRegionAvail().x));
    if (settings_category_ == 0) {
      SettingsField("房间", [&] { SettingsText("##room", &settings_draft_.room_id); });
      ImGui::Checkbox("自动创建房间", &settings_draft_.auto_open_room);
#if defined(_WIN32)
      ImGui::Separator();
      ImGui::Checkbox("启动时启用双目鱼眼矫正", &settings_draft_.stereo_fisheye_enabled);
      SettingsField("双目鱼眼标定文件", [&] {
        SettingsText("##fisheye_file", &settings_draft_.stereo_fisheye_calibration);
      });
      ImGui::Checkbox("启动时启用环视鱼眼矫正", &settings_draft_.surround_fisheye_enabled);
      for (auto& entry : settings_draft_.surround_fisheye_calibrations) {
        const std::string source = "surround_" + entry.first;
        const std::string label = std::string(ui::SettingLabel(source)) + "标定文件";
        SettingsField(label.c_str(), [&] {
          SettingsText("##file", &entry.second);
        });
      }
      ImGui::TextDisabled("原始／矫正切换：%s", ActionKeyLabel("toggle_fisheye"));
#endif
    }
    if (settings_category_ == 1) {
      const char* labels[] = {"左上设备", "右上设备", "左下设备", "右下设备"};
      if (ImGui::BeginTable("DevicePositions", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (size_t index = 0; index < settings_draft_.device_slots.size(); ++index) {
          ImGui::TableNextColumn();
          SettingsField(labels[index], [&] {
            SettingsText("##device", &settings_draft_.device_slots[index]);
          });
        }
        ImGui::EndTable();
      }
    }
    if (settings_category_ == 2) {
      SettingsField("方向盘转角范围（度）", [&] {
        ImGui::InputDouble("##range", &settings_draft_.steering_wheel_range_deg);
      });
      ImGui::Checkbox("已完成舵机标定", &settings_draft_.steering_servo_calibrated);
      ImGui::Separator();
      ImGui::BeginDisabled(!settings_draft_.steering_servo_calibrated);
      if (ImGui::BeginTable("ServoAngles", 3, ImGuiTableFlags_SizingStretchSame)) {
        const char* labels[] = {"左转角度（度）", "回中角度（度）", "右转角度（度）"};
        double* angles[] = {&settings_draft_.steering_servo_left_deg,
                            &settings_draft_.steering_servo_center_deg,
                            &settings_draft_.steering_servo_right_deg};
        for (int angle = 0; angle < 3; ++angle) {
          ImGui::TableNextColumn();
          SettingsField(labels[angle], [&] { ImGui::InputDouble("##angle", angles[angle]); });
        }
        ImGui::EndTable();
      }
      ImGui::EndDisabled();
    }
    if (settings_category_ == 3 && ImGui::BeginTable("KeyboardBindings", 2,
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("操作", ImGuiTableColumnFlags_WidthStretch, 0.4f);
      ImGui::TableSetupColumn("绑定按键", ImGuiTableColumnFlags_WidthStretch, 0.6f);
      ImGui::TableHeadersRow();
      for (auto& binding : settings_draft_.key_bindings) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", ui::ActionLabel(binding.first));
        ImGui::TableSetColumnIndex(1);
        ImGui::PushID(binding.first.c_str());
          int remove_index = -1;
          for (size_t index = 0; index < binding.second.size(); ++index) {
            ImGui::PushID(static_cast<int>(index));
            ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - 40.0f));
            SettingsText("##key", &binding.second[index]);
            if (binding.second.size() > 1) {
              ImGui::SameLine();
              if (ImGui::SmallButton("-")) remove_index = static_cast<int>(index);
              if (ImGui::IsItemHovered()) ImGui::SetTooltip("移除此按键");
            }
            ImGui::PopID();
          }
          if (remove_index >= 0) binding.second.erase(binding.second.begin() + remove_index);
          if (ImGui::SmallButton("+")) binding.second.push_back("");
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("添加按键");
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    if (settings_category_ == 4) {
      for (auto entry = settings_draft_.rtc_settings.begin();
           entry != settings_draft_.rtc_settings.end(); ++entry) {
        DrawRtcSetting(entry.key(), &entry.value());
      }
    }
    ImGui::PopItemWidth();
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::Separator();
    const float actions_width = ImGui::CalcTextSize("更多撤销修改保存设置").x +
        ImGui::GetStyle().FramePadding.x * 6 + ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("SettingsStatus", ImVec2(std::max(1.0f,
        ImGui::GetContentRegionAvail().x - actions_width - ImGui::GetStyle().ItemSpacing.x),
        ImGui::GetFrameHeight()), false, ImGuiWindowFlags_NoScrollbar);
    ImGui::AlignTextToFramePadding();
    const bool failed = settings_status_.find("保存失败：") == 0;
    ImGui::TextColored(failed ? ImVec4(1, 0.49f, 0.42f, 1) : ui::Muted(), "%s",
        settings_status_.empty() ? "保存后重启生效" : settings_status_.c_str());
    if (ImGui::IsItemHovered() && !settings_status_.empty()) {
      ImGui::SetTooltip("%s", settings_status_.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("更多")) ImGui::OpenPopup("SettingsMore");
    if (ImGui::BeginPopup("SettingsMore")) {
      if (ImGui::MenuItem("恢复默认设置")) {
        const auto rtc_settings = settings_draft_.rtc_settings;
        settings_draft_ = rtc_console::AppConfig{};
        settings_draft_.rtc_settings = rtc_settings;
        settings_status_ = "已恢复默认设置，尚未保存。";
      }
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("撤销修改")) {
      settings_draft_ = saved_settings_;
      settings_status_.clear();
    }
    ImGui::SameLine();
    if (ui::PrimaryButton("保存设置")) {
      try {
        rtc_console::SaveConfig(rtc_cfg_path_, settings_draft_);
        saved_settings_ = settings_draft_;
        settings_status_ = "已保存，重启后生效。";
        AppendLog("设置已保存，重启后生效");
      } catch (const std::exception& error) {
        settings_status_ = std::string("保存失败：") + error.what();
      }
    }
    ImGui::End();
  }

  void DrawControlPanel(const UiLayout& layout) {
    const ImGuiWindowFlags window_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::SetNextWindowPos(layout.control_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(layout.control_size, ImGuiCond_Always);

    ImGui::Begin("连接与设备", nullptr, window_flags);

    ui::Heading("连接与设备");
    const bool stacked = layout.control_size.x < 920.0f;
    if (stacked) {
      if (ui::PageTab("会话与媒体", connections_tab_ == 0)) connections_tab_ = 0;
      ImGui::SameLine();
      if (ui::PageTab("设备反馈", connections_tab_ == 1)) connections_tab_ = 1;
    }
    const float body_height = ImGui::GetContentRegionAvail().y;
    if (ImGui::BeginTable("ControlBody", stacked ? 1 : 2,
                          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings,
                          ImVec2(-FLT_MIN, body_height))) {
      ImGui::TableSetupColumn("操作", ImGuiTableColumnFlags_WidthStretch,
                              1.0f);
      if (!stacked) {
        ImGui::TableSetupColumn("反馈", ImGuiTableColumnFlags_WidthStretch,
                                1.0f);
      }
      ImGui::TableNextRow();

      if (!stacked || connections_tab_ == 0) {
        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 12));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6));
        if (ImGui::BeginChild("ControlLeftCard", ImVec2(0, 0),
                ImGuiChildFlags_Borders)) {
          ui::Section("房间会话");
          const float side_btn_w = ImGui::CalcTextSize("刷新音频").x +
              ImGui::GetStyle().FramePadding.x * 2;
          const float action_btn_w = 108.0f;

          ImGui::TextDisabled("房间  /");
          ImGui::SameLine();
          ImGui::TextUnformatted(open_room_id_);
          if (ui::PrimaryButton("创建房间", ImVec2(action_btn_w, 0))) {
            EnsureAudioSource();
            const RtcErrorCode code =
                RtcOpenRoom(open_room_id_, RtcRoomType::VideoBroadcasting, false);
            AppendLogWithCode("RtcOpenRoom", code);
          }
          ImGui::SameLine();
          if (ImGui::Button("关闭房间", ImVec2(action_btn_w, 0))) {
            const RtcErrorCode code = RtcCloseRoom(open_room_id_);
            AppendLogWithCode("RtcCloseRoom", code);
            if (code == RtcErrorCode::OK) {
              ResetSessionStateOnUi();
              ResetVehicleControlOnUi(true);
            }
          }

          const float room_combo_w =
              std::max(120.0f, ImGui::GetContentRegionAvail().x - 86.0f - 6.0f);
          ImGui::SetNextItemWidth(room_combo_w);
          if (ImGui::BeginCombo(
                  "##rooms_combo",
                  rooms_.empty() || selected_room_ < 0 ||
                          selected_room_ >= static_cast<int>(rooms_.size())
                      ? "（无）"
                      : rooms_[selected_room_].c_str())) {
            for (int i = 0; i < static_cast<int>(rooms_.size()); ++i) {
              const bool selected = (i == selected_room_);
              if (ImGui::Selectable(rooms_[i].c_str(), selected)) {
                selected_room_ = i;
              }
              if (selected) {
                ImGui::SetItemDefaultFocus();
              }
            }
            ImGui::EndCombo();
          }
          ImGui::SameLine();
          if (ImGui::Button("查询", ImVec2(80.0f, 0))) {
            QueryRooms();
          }
          if (ui::PrimaryButton("加入房间", ImVec2(action_btn_w, 0))) {
            JoinSelectedRoom();
          }
          ImGui::SameLine();
          if (ImGui::Button("离开房间", ImVec2(action_btn_w, 0))) {
            const RtcErrorCode code = RtcLeaveRoom();
            AppendLogWithCode("RtcLeaveRoom", code);
            if (code == RtcErrorCode::OK) {
              ResetSessionStateOnUi();
              ResetVehicleControlOnUi(true);
            }
          }

          ImGui::Spacing();
          ui::Section("媒体设备");
          ImGui::TextDisabled("视频源");
          const float source_combo_w =
              std::max(120.0f, ImGui::GetContentRegionAvail().x - side_btn_w - 6.0f);
          ImGui::SetNextItemWidth(source_combo_w);
          if (ImGui::BeginCombo(
                  "##video_source_combo",
                  video_sources_.empty() ? "（无）"
                                         : video_sources_[selected_video_source_].c_str())) {
            for (int i = 0; i < static_cast<int>(video_sources_.size()); ++i) {
              const bool selected = (i == selected_video_source_);
              if (ImGui::Selectable(video_sources_[i].c_str(), selected)) {
                selected_video_source_ = i;
              }
              if (selected) {
                ImGui::SetItemDefaultFocus();
              }
            }
            ImGui::EndCombo();
          }
          ImGui::SameLine();
          if (ImGui::Button("刷新", ImVec2(side_btn_w, 0))) {
            LoadVideoSourceList();
          }

          ImGui::Spacing();
          ImGui::AlignTextToFramePadding();
          ImGui::TextDisabled("音频设备");
          ImGui::SameLine();
          const float audio_refresh_x =
              ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
              side_btn_w;
          ImGui::SetCursorPosX(audio_refresh_x);
          if (ImGui::Button("刷新音频", ImVec2(side_btn_w, 0))) {
            LoadAudioDeviceLists();
            ApplyAudioInputSelection();
            ApplyAudioOutputSelection();
          }
          if (ImGui::BeginTable("AudioDeviceSelectors", 2,
                                ImGuiTableFlags_SizingStretchSame |
                                    ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("输入设备");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("输出设备");
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (DrawAudioDeviceCombo("##audio_input_combo",
                                     audio_input_choices_,
                                     &selected_audio_input_)) {
              ApplyAudioInputSelection();
            }
            ImGui::TableSetColumnIndex(1);
            if (DrawAudioDeviceCombo("##audio_output_combo",
                                     audio_output_choices_,
                                     &selected_audio_output_)) {
              ApplyAudioOutputSelection();
            }
            ImGui::EndTable();
          }
          if (ImGui::Button(mic_muted_.load() ? "取消静音" : "静音")) {
            mic_muted_.store(!mic_muted_.load());
            AppendLog(mic_muted_.load() ? "麦克风已静音" : "麦克风已取消静音");
          }
          ImGui::SameLine();
          ImGui::Text("麦克风 %s", mic_muted_.load() ? "已静音" :
              (audio_capture_.running() ? "采集中" : "未采集"));
          if (output_enabled_.load() &&
              (!remote_audio_player_.running() || playback_errors_.load() >= 3)) {
            ImGui::TextColored(ImVec4(1, 0.55f, 0.25f, 1), "播放异常，正在重试");
          }
          ImGui::TextDisabled("回声消除（近 1 秒）：%s",
              RtcAudioEchoCancellationEnabled() ? "已启用" : "未启用");

          if (ImGui::CollapsingHeader("媒体统计")) {
            ImGui::Text("接收：视频 %llu 帧 / 音频 %llu 帧",
                static_cast<unsigned long long>(remote_video_frames_.load()),
                static_cast<unsigned long long>(remote_audio_frames_.load()));
            const auto playback = remote_audio_player_.stats();
            ImGui::Text("采集 %llu 帧 / 播放入队成功 %llu 帧",
                static_cast<unsigned long long>(captured_audio_frames_.load()),
                static_cast<unsigned long long>(playback.pushed_frames - session_playback_.pushed_frames));
            ImGui::Text("播放丢旧 %llu / 硬清 %llu / 失败 %llu",
                static_cast<unsigned long long>(playback.dropped_old_frames - session_playback_.dropped_old_frames),
                static_cast<unsigned long long>(playback.hard_clears - session_playback_.hard_clears),
                static_cast<unsigned long long>(playback.failed_pushes - session_playback_.failed_pushes));
            ImGui::Text("本地音频发送：%llu 帧",
                static_cast<unsigned long long>(local_audio_frames_.load()));
          }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);

      }
      if (!stacked || connections_tab_ == 1) {
        ImGui::TableSetColumnIndex(stacked ? 0 : 1);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 12));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 8));
        if (ImGui::BeginChild("EdgeFeedbackCard", ImVec2(0, 0),
                ImGuiChildFlags_Borders)) {
          DrawEdgeFeedbackPanel();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
      }
      ImGui::EndTable();
    }

    ImGui::End();
  }

  std::mutex device_identity_mutex_;
  rtc_console::DeviceSlotRegistry device_slots_;

  std::array<rtc_console::DeviceSlot, 4> SnapshotDeviceSlots() {
    std::lock_guard<std::mutex> lock(device_identity_mutex_);
    return device_slots_.Snapshot();
  }

  bool IsBoundSession(RtcSessionId sessionid) {
    if (sessionid == 0) return false;
    const auto slots = SnapshotDeviceSlots();
    return std::any_of(slots.begin(), slots.end(),
        [sessionid](const rtc_console::DeviceSlot& slot) {
          return slot.session_id == sessionid;
        });
  }

  std::string DeviceLabel(RtcSessionId sessionid) {
    std::lock_guard<std::mutex> lock(device_identity_mutex_);
    return device_slots_.Label(sessionid);
  }

  void DrawEdgeFeedbackPanel(bool compact = false) {
    if (!compact) {
      ui::Section("设备反馈");
    }

    const uint32_t selected_target =
        vehicle_control_targets_.selected_target();
    const bool target_ready =
        vehicle_control_targets_.selected_target_ready();
    EdgeFeedbackView feedback;
    bool has_feedback = false;
    if (selected_target != 0) {
      std::lock_guard<std::mutex> lock(edge_feedback_mutex_);
      const auto it = edge_feedback_by_session_.find(selected_target);
      if (it != edge_feedback_by_session_.end()) {
        feedback = it->second;
        has_feedback = true;
      }
    }

    if (compact) {
      ImGui::TextColored(vehicle_takeover_active_ ? ImVec4(0.35f, 0.80f, 0.50f, 1.0f)
                     : ImVec4(0.65f, 0.65f, 0.65f, 1.0f),
             "%s", vehicle_takeover_active_ ? "接管中" : "待命");
      if (ImGui::BeginTable("DrivingStatus", 4,
                            ImGuiTableFlags_SizingStretchSame |
                            ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("控制链路");
        ImGui::TextColored(target_ready ? ImVec4(0.35f, 0.80f, 0.50f, 1.0f)
                                        : ImVec4(0.95f, 0.35f, 0.35f, 1.0f),
                           "%s", target_ready ? "就绪" : "未就绪");
        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("档位");
        ImGui::TextUnformatted(has_feedback ? VehicleGearText(feedback.state.active_gear) : "-");
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("看门狗");
        ImGui::TextUnformatted(!has_feedback ? "等待反馈" : feedback.state.watchdog_stopped ? "已停止" : "正常");
        ImGui::TableSetColumnIndex(3);
        ImGui::TextDisabled("反馈间隔");
        if (has_feedback) {
          const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - feedback.updated_at).count();
          ImGui::Text("%lld ms", static_cast<long long>(age));
        } else {
          ImGui::TextUnformatted("-");
        }
        ImGui::EndTable();
      }
      return;
    }
    if (ImGui::BeginTable("EdgeFeedbackTable", 2,
                          ImGuiTableFlags_SizingStretchProp |
                              ImGuiTableFlags_NoSavedSettings)) {
      ImGui::TableSetupColumn("字段", ImGuiTableColumnFlags_WidthFixed,
                              118.0f);
      ImGui::TableSetupColumn("数值", ImGuiTableColumnFlags_WidthStretch,
                              1.0f);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("设备");
      ImGui::TableSetColumnIndex(1);
      if (selected_target == 0) {
        ImGui::TextDisabled("未选择");
      } else {
        ImGui::TextWrapped("%s", DeviceLabel(selected_target).c_str());
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("控制链路");
      ImGui::TableSetColumnIndex(1);
      if (target_ready) {
        ImGui::TextColored(ImVec4(0.35f, 0.80f, 0.50f, 1.0f), "就绪");
      } else {
        ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.25f, 1.0f), "未就绪");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("反馈序号");
      ImGui::TableSetColumnIndex(1);
      if (has_feedback) {
        ImGui::Text("%llu",
                    static_cast<unsigned long long>(feedback.envelope_seq));
      } else {
        ImGui::TextDisabled("等待反馈");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("当前档位");
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(
          has_feedback ? VehicleGearText(feedback.state.active_gear) : "-");

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("驾驶指令序号");
      ImGui::TableSetColumnIndex(1);
      if (has_feedback) {
        ImGui::Text("%llu", static_cast<unsigned long long>(
                                feedback.state.last_received_drive_seq));
      } else {
        ImGui::TextUnformatted("-");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("看门狗");
      ImGui::TableSetColumnIndex(1);
      if (!has_feedback) {
        ImGui::TextUnformatted("-");
      } else if (feedback.state.watchdog_stopped) {
        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "已停止");
      } else {
        ImGui::TextColored(ImVec4(0.35f, 0.80f, 0.50f, 1.0f), "正常");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("最近更新");
      ImGui::TableSetColumnIndex(1);
      if (has_feedback) {
        const auto now = std::chrono::steady_clock::now();
        const auto age = now >= feedback.updated_at
                             ? now - feedback.updated_at
                             : std::chrono::steady_clock::duration::zero();
        const auto age_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(age).count();
        ImGui::Text("%lld ms 前", static_cast<long long>(age_ms));
      } else {
        ImGui::TextUnformatted("-");
      }

      ImGui::EndTable();
    }
  }

  void ClearVehicleInput() {
    vehicle_takeover_active_ = false;
    steering_wheel_angle_deg_ = 0.0;
    vehicle_keyboard_input_ = rtc_console::VehicleControlInput();
    vehicle_gamepad_input_ = rtc_console::VehicleControlInput();
    vehicle_input_ = rtc_console::VehicleControlInput();
    vehicle_keyboard_active_ = false;
    vehicle_gamepad_active_ = false;
  }

  void SetVehicleEmergencyStop() {
    vehicle_keyboard_input_ = rtc_console::VehicleControlInput();
    vehicle_gamepad_input_ = rtc_console::VehicleControlInput();
    vehicle_input_ = rtc_console::VehicleControlInput();
    vehicle_input_.emergency_stop = true;
    vehicle_keyboard_active_ = false;
    vehicle_gamepad_active_ = false;
  }

  void AdjustVehicleThrottle(float delta) {
    const float previous = vehicle_throttle_;
    vehicle_throttle_ =
        rtc_console::ClampVehicleThrottle(vehicle_throttle_ + delta);
    if (vehicle_throttle_ != previous) {
      std::ostringstream oss;
      oss << "油门设定已调整为 " << vehicle_throttle_;
      AppendLog(oss.str());
    }
  }

  bool ActionPressed(const std::string& action, bool repeat = false) const {
    for (const auto key : key_bindings_.at(action)) {
      if (ImGui::IsKeyPressed(key, repeat)) return true;
    }
    return false;
  }

  bool ActionDown(const std::string& action) const {
    for (const auto key : key_bindings_.at(action)) {
      if (ImGui::IsKeyDown(key)) return true;
    }
    return false;
  }

  void UpdateVehicleInputFromKeyboard() {
#if defined(_WIN32)
    if (!ImGui::GetIO().WantTextInput && ActionPressed("toggle_fisheye")) {
      if ((!fisheye_calibration_ && surround_fisheye_calibrations_.empty()) ||
          !fisheye_renderer_.Error().empty()) {
        AppendLog("无法启用鱼眼矫正，请检查标定文件和 GPU 初始化日志");
      } else {
        const bool enable = !(render_fisheye_ || render_surround_fisheye_);
        render_fisheye_ = enable && fisheye_calibration_ != nullptr;
        render_surround_fisheye_ = enable && !surround_fisheye_calibrations_.empty();
        fisheye_hint_until_ms_ = SteadyTimeMs() + 1500;
        AppendLog(enable ? "双目／环视显示：鱼眼矫正画面" : "双目／环视显示：原始画面");
      }
    }
#endif
    if (ActionPressed("toggle_interleave")) {
      render_lr_pixel_interleave_ = !render_lr_pixel_interleave_;
    }

    const std::string selection_actions[] = {
      "select_1", "select_2", "select_3", "select_4"};
    if (viewed_session_ != 0 && ActionPressed("toggle_view")) {
      const auto mode = video_view_state_.Get(viewed_session_);
      SendVideoViewControl(mode == vts_rtc::vision::ViewMode::Binocular
                               ? vts_rtc::vision::ViewMode::Surround
                               : vts_rtc::vision::ViewMode::Binocular,
                           viewed_session_);
    }
    for (size_t slot = 0; slot < 4; ++slot) {
      if (!ActionPressed(selection_actions[slot])) {
        continue;
      }
      if (viewed_session_ != 0 &&
          video_view_state_.Get(viewed_session_) != vts_rtc::vision::ViewMode::Binocular) {
        const auto requested_mode = static_cast<vts_rtc::vision::ViewMode>(
          static_cast<uint32_t>(vts_rtc::vision::ViewMode::SurroundFront) + slot);
        SendVideoViewControl(video_view_state_.Get(viewed_session_) == requested_mode
                     ? vts_rtc::vision::ViewMode::Surround
                     : requested_mode,
                             viewed_session_);
        break;
      }
      const auto slots = SnapshotDeviceSlots();
      if (slots[slot].session_id == 0) {
        AppendLog("无法接管：该画面位置没有设备");
        return;
      }
      const auto target = slots[slot].session_id;
      const auto next_view = viewed_session_ == target ? 0 : target;
      if (!vehicle_takeover_active_) {
        viewed_session_ = next_view;
        return;
      }
      const bool lateral_stopped = gamepad_dog_actions_.StopForDisconnect(
          [this](vts_rtc::vehicle::DogActionType action, float speed, bool log_success) {
            return SendVehicleDogAction(action, speed, log_success);
          });
      SetVehicleEmergencyStop();
      const bool previous_ready = vehicle_control_targets_.selected_target_ready();
      const bool previous_stopped = SendVehicleDriveCommand(true);
      ClearVehicleInput();
      vehicle_control_enabled_ = false;
      if ((previous_ready && !previous_stopped) ||
          (!lateral_stopped && gamepad_dog_actions_.lateral_active())) {
        AppendLog("接管已取消：前一设备停止指令发送失败");
        return;
      }
      viewed_session_ = next_view;
      return;
    }

    if (ActionPressed("release_takeover")) {
      if (vehicle_takeover_active_) {
        gamepad_dog_actions_.StopForDisconnect(
            [this](vts_rtc::vehicle::DogActionType action, float speed, bool log_success) {
              return SendVehicleDogAction(action, speed, log_success);
            });
        SetVehicleEmergencyStop();
        SendVehicleDriveCommand(true);
        ClearVehicleInput();
        vehicle_control_enabled_ = false;
      }
      return;
    }
    const bool brake_takeover = !ImGui::GetIO().WantTextInput &&
      ActionPressed("brake_takeover");
    if ((ActionPressed("takeover") || brake_takeover) &&
      !vehicle_takeover_active_) {
      const auto targets = vehicle_control_targets_.AvailableTargets();
      if (!IsBoundSession(viewed_session_) ||
          std::find(targets.begin(), targets.end(), viewed_session_) == targets.end()) {
        AppendLog("无法接管：当前设备控制链路尚未就绪");
        return;
      }
      if (vehicle_control_targets_.SelectTarget(viewed_session_) &&
          vehicle_control_targets_.selected_target_ready()) {
        ClearVehicleInput();
        if (brake_takeover) {
          vehicle_keyboard_input_.emergency_stop = true;
          vehicle_keyboard_active_ = true;
          MergeVehicleInputs();
        }
        if (SendVehicleDriveCommand(true)) {
          vehicle_takeover_active_ = true;
          vehicle_control_enabled_ = true;
          AppendLog("已进入接管状态，设备：" + std::to_string(viewed_session_));
        }
      }
      return;
    }

    if (!vehicle_takeover_active_) {
      return;
    }
    if (ImGui::GetIO().WantTextInput) {
      vehicle_keyboard_input_ = rtc_console::VehicleControlInput();
      vehicle_keyboard_active_ = false;
      return;
    }
    if (ActionPressed("gear_forward")) {
      SendVehicleGear(vts_rtc::vehicle::VehicleGear::Forward);
    } else if (ActionPressed("gear_neutral")) {
      SendVehicleGear(vts_rtc::vehicle::VehicleGear::Neutral);
    } else if (ActionPressed("gear_reverse")) {
      SendVehicleGear(vts_rtc::vehicle::VehicleGear::Reverse);
    }
    if (ActionPressed("throttle_up", true)) {
      AdjustVehicleThrottle(kVehicleThrottleStep);
    }
    if (ActionPressed("throttle_down", true)) {
      AdjustVehicleThrottle(-kVehicleThrottleStep);
    }
    if (ActionPressed("stop_and_release")) {
      SetVehicleEmergencyStop();
      SendVehicleDriveCommand(true);
      ClearVehicleInput();
      vehicle_control_enabled_ = false;
      return;
    }

    const bool forward = ActionDown("forward");
    const bool reverse = ActionDown("reverse");
    const bool left = ActionDown("left");
    const bool right = ActionDown("right");
    steering_wheel_angle_deg_ = rtc_console::UpdateSteeringAngle(
      steering_wheel_angle_deg_, left, right, ImGui::GetIO().DeltaTime,
      steering_wheel_range_deg_);
    const bool emergency_stop = ActionDown("brake_takeover") ||
      ActionDown("emergency_stop");
    const bool any_key =
        forward || reverse || left || right || emergency_stop;
    if (!any_key) {
      if (vehicle_keyboard_active_) {
        vehicle_keyboard_input_ = rtc_console::VehicleControlInput();
        vehicle_keyboard_active_ = false;
        MergeVehicleInputs();
        SendVehicleDriveCommand(true);
        vehicle_control_enabled_ = vehicle_gamepad_active_;
      }
      return;
    }

    vehicle_keyboard_input_.forward = forward;
    vehicle_keyboard_input_.reverse = reverse;
    vehicle_keyboard_input_.left = left;
    vehicle_keyboard_input_.right = right;
    vehicle_keyboard_input_.emergency_stop = emergency_stop;
    vehicle_keyboard_active_ = true;
    vehicle_control_enabled_ = true;
  }

  float NormalizeGamepadAxis(Sint16 value) const {
    const float normalized =
        value < 0 ? static_cast<float>(value) / 32768.0f
                  : static_cast<float>(value) / 32767.0f;
    return std::fabs(normalized) < kGamepadAxisDeadzone ? 0.0f : normalized;
  }

  float NormalizeGamepadTrigger(Sint16 value) const {
    const float normalized =
        value <= 0 ? 0.0f : static_cast<float>(value) / 32767.0f;
    return normalized < kGamepadTriggerThreshold ? 0.0f : normalized;
  }

  void CloseGamepad() {
    if (gamepad_) {
      SDL_CloseGamepad(gamepad_);
      gamepad_ = nullptr;
    }
  }

  bool EnsureGamepad() {
    if (gamepad_ && SDL_GamepadConnected(gamepad_)) {
      return true;
    }
    CloseGamepad();

    int count = 0;
    SDL_JoystickID* gamepads = SDL_GetGamepads(&count);
    if (!gamepads || count <= 0) {
      if (gamepads) {
        SDL_free(gamepads);
      }
      return false;
    }

    gamepad_ = SDL_OpenGamepad(gamepads[0]);
    SDL_free(gamepads);
    if (!gamepad_) {
      return false;
    }

    const char* name = SDL_GetGamepadName(gamepad_);
    AppendLog(std::string("手柄已连接：") +
              (name ? name : "unknown"));
    return true;
  }

  bool IsGamepadButtonDown(SDL_GamepadButton button) const {
    return gamepad_ && SDL_GetGamepadButton(gamepad_, button);
  }

  void UpdateVehicleInputFromGamepad() {
    if (!vehicle_takeover_active_) {
      return;
    }
    if (!EnsureGamepad()) {
      const bool drive_was_active = vehicle_gamepad_active_;
      const bool lateral_was_active = gamepad_dog_actions_.lateral_active();
      const bool lateral_stopped = gamepad_dog_actions_.StopForDisconnect(
          [this](vts_rtc::vehicle::DogActionType action, float speed,
                 bool log_success) {
            return SendVehicleDogAction(action, speed, log_success);
          });
      if (vehicle_gamepad_active_) {
        vehicle_gamepad_input_ = rtc_console::VehicleControlInput();
        vehicle_gamepad_active_ = false;
        MergeVehicleInputs();
        SendVehicleDriveCommand(true);
        vehicle_control_enabled_ = vehicle_keyboard_active_;
      }
      if (drive_was_active ||
          (lateral_was_active && lateral_stopped)) {
        AppendLog("手柄已断开，已清空手柄输入");
      }
      return;
    }

    const bool dpad_up =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_DPAD_UP);
    const bool dpad_down =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    const bool dpad_left =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    const bool dpad_right =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    const bool stand =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_NORTH);
    const bool lie_down =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_SOUTH);
    const bool brake =
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ||
        IsGamepadButtonDown(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    const float rotation =
        NormalizeGamepadAxis(SDL_GetGamepadAxis(gamepad_,
                                                SDL_GAMEPAD_AXIS_RIGHTX));
    const float speed_up =
        NormalizeGamepadTrigger(SDL_GetGamepadAxis(gamepad_,
                                                   SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    const float speed_down =
        NormalizeGamepadTrigger(SDL_GetGamepadAxis(gamepad_,
                                                   SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    const uint64_t now_ms = SteadyTimeMs();
    if (speed_up > 0.0f &&
        now_ms - last_gamepad_throttle_change_ms_ >=
            kGamepadThrottleRepeatMs) {
      AdjustVehicleThrottle(kVehicleThrottleStep);
      last_gamepad_throttle_change_ms_ = now_ms;
    }
    if (speed_down > 0.0f &&
        now_ms - last_gamepad_throttle_change_ms_ >=
            kGamepadThrottleRepeatMs) {
      AdjustVehicleThrottle(-kVehicleThrottleStep);
      last_gamepad_throttle_change_ms_ = now_ms;
    }

    gamepad_dog_actions_.Update(
        dpad_left, dpad_right, stand, lie_down, vehicle_throttle_, now_ms,
        [this](vts_rtc::vehicle::DogActionType action, float speed,
               bool log_success) {
          return SendVehicleDogAction(action, speed, log_success);
        });

    const bool active =
        dpad_up || dpad_down || brake || rotation != 0.0f;
    if (!active) {
      if (vehicle_gamepad_active_) {
        vehicle_gamepad_input_ = rtc_console::VehicleControlInput();
        vehicle_gamepad_active_ = false;
        MergeVehicleInputs();
        SendVehicleDriveCommand(true);
        vehicle_control_enabled_ = vehicle_keyboard_active_;
      }
      return;
    }

    vehicle_gamepad_input_ = rtc_console::VehicleControlInput();
    vehicle_gamepad_input_.forward = dpad_up && !dpad_down;
    vehicle_gamepad_input_.reverse = dpad_down && !dpad_up;
    vehicle_gamepad_input_.left = rotation < 0.0f;
    vehicle_gamepad_input_.right = rotation > 0.0f;
    vehicle_gamepad_input_.emergency_stop = brake;
    vehicle_gamepad_active_ = true;
    vehicle_control_enabled_ = true;
  }

  void MergeVehicleInputs() {
    if (vehicle_keyboard_input_.emergency_stop || vehicle_gamepad_input_.emergency_stop) {
      vehicle_input_ = rtc_console::VehicleControlInput();
      vehicle_input_.emergency_stop = true;
      return;
    }
    if (vehicle_gamepad_active_) {
      vehicle_input_ = vehicle_gamepad_input_;
      return;
    }
    if (vehicle_keyboard_active_) {
      vehicle_input_ = vehicle_keyboard_input_;
      return;
    }
    vehicle_input_ = rtc_console::VehicleControlInput();
  }

  vts_rtc::vehicle::DriveCommand CurrentVehicleDriveCommand() const {
    rtc_console::VehicleControlInput input = vehicle_input_;
    input.throttle = vehicle_throttle_;
    return rtc_console::MakeVehicleDriveCommand(input);
  }

  bool IsSameVehicleCommand(
      const vts_rtc::vehicle::DriveCommand& lhs,
      const vts_rtc::vehicle::DriveCommand& rhs) const {
    return lhs.drive_direction == rhs.drive_direction &&
           lhs.steering_direction == rhs.steering_direction &&
           lhs.throttle == rhs.throttle && lhs.brake == rhs.brake;
  }

  void TickVehicleControl(uint64_t now_ms) {
    if (!vehicle_control_enabled_ && !vehicle_takeover_active_) {
      return;
    }
    if (!vehicle_control_targets_.selected_target_ready()) {
      if (vehicle_takeover_active_) {
        ClearVehicleInput();
        vehicle_control_enabled_ = false;
      }
      return;
    }
    if (now_ms - last_vehicle_control_sent_ms_ < kVehicleDriveIntervalMs) {
      return;
    }
    last_vehicle_control_sent_ms_ = now_ms;
    SendVehicleDriveCommand(false);
  }

  bool SendVehicleDriveCommand(bool force_log) {
    const RtcSessionId target =
        vehicle_control_targets_.selected_target();
    if (!IsBoundSession(target)) {
      if (force_log) {
        AppendLog("无法发送控制：请先选择设备");
      }
      return false;
    }
    if (!vehicle_control_targets_.selected_target_ready()) {
      if (force_log) {
        AppendLog("无法发送控制：所选设备尚未就绪");
      }
      return false;
    }

    const vts_rtc::vehicle::DriveCommand command =
        CurrentVehicleDriveCommand();
    const vts_rtc::vehicle::EncodeResult encoded =
        vts_rtc::vehicle::EncodeDriveCommand(vehicle_control_seq_++, command);
    if (!encoded) {
      AppendLog(std::string("车辆控制编码失败：") +
                encoded.error_message);
      return false;
    }

    const RtcErrorCode code = RtcSendData(
        target, vts_rtc::vehicle::kVehicleControlChannelLabel,
        reinterpret_cast<const char*>(encoded.payload.data()),
        encoded.payload.size());
    const bool ok = code == RtcErrorCode::OK;
    const bool command_changed =
        !has_last_vehicle_command_ ||
        !IsSameVehicleCommand(command, last_vehicle_command_);
    if (!ok) {
      const uint64_t now_ms = SteadyTimeMs();
      if (force_log || now_ms - last_vehicle_send_error_log_ms_ >= 1000) {
        AppendLogWithCode("RtcSendData(vehicle.control.v1)", code);
        last_vehicle_send_error_log_ms_ = now_ms;
      }
      return false;
    }

    if (force_log || command_changed) {
      std::ostringstream oss;
      oss << "Vehicle control sent to " << target
          << " drive=" << DriveDirectionText(command.drive_direction)
          << " steering=" << SteeringDirectionText(command.steering_direction)
          << " throttle=" << command.throttle
          << " brake=" << command.brake;
      AppendLog(oss.str());
    }
    last_vehicle_command_ = command;
    has_last_vehicle_command_ = true;
    return true;
  }

  bool SendVehicleGear(vts_rtc::vehicle::VehicleGear gear) {
    const RtcSessionId target = vehicle_control_targets_.selected_target();
    if (!vehicle_takeover_active_ || !IsBoundSession(target) ||
        !vehicle_control_targets_.selected_target_ready()) {
      AppendLog("无法切换档位：接管设备尚未就绪");
      return false;
    }

    vts_rtc::vehicle::SetGear command;
    command.request_id = vehicle_event_request_id_++;
    command.gear = gear;
    const auto encoded =
        vts_rtc::vehicle::EncodeSetGear(vehicle_control_seq_++, command);
    if (!encoded) {
      AppendLog(std::string("档位请求编码失败：") + encoded.error_message);
      return false;
    }
    const RtcErrorCode code = RtcSendData(
        target, vts_rtc::vehicle::kVehicleEventChannelLabel,
        reinterpret_cast<const char*>(encoded.payload.data()),
        encoded.payload.size());
    if (code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcSendData(vehicle.event.v1 set_gear)", code);
      return false;
    }
    AppendLog(std::string("档位请求已入队：") + VehicleGearText(gear));
    return true;
  }

  bool SendVehicleDogAction(vts_rtc::vehicle::DogActionType action,
                            float speed,
                            bool log_success = true) {
    const RtcSessionId target =
        vehicle_control_targets_.selected_target();
    if (!IsBoundSession(target)) {
      AppendLog("无法发送动作：请先选择设备");
      return false;
    }
    if (!vehicle_control_targets_.selected_target_ready()) {
      AppendLog("无法发送动作：所选设备尚未就绪");
      return false;
    }

    vts_rtc::vehicle::DogAction dog_action;
    dog_action.request_id = vehicle_event_request_id_++;
    dog_action.action = action;
    dog_action.speed = speed;
    const vts_rtc::vehicle::EncodeResult encoded =
        vts_rtc::vehicle::EncodeDogAction(vehicle_control_seq_++, dog_action);
    if (!encoded) {
      AppendLog(std::string("动作请求编码失败：") +
                encoded.error_message);
      return false;
    }

    const RtcErrorCode code = RtcSendData(
        target, vts_rtc::vehicle::kVehicleEventChannelLabel,
        reinterpret_cast<const char*>(encoded.payload.data()),
        encoded.payload.size());
    if (code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcSendData(vehicle.event.v1 dog_action)", code);
      return false;
    }

    if (log_success) {
      AppendLog(std::string("动作请求已入队：") + DogActionText(action));
    }
    vehicle_event_acks_.TrackDogAction(dog_action.request_id, action,
                                       log_success);
    return true;
  }

  bool SendVideoViewControl(vts_rtc::vision::ViewMode enable_view,
                            RtcSessionId target = 0) {
    if (target == 0) target = vehicle_control_targets_.selected_target();
    if (!IsBoundSession(target)) return false;
    if (target == 0) {
      AppendLog("无法切换画面：请先选择设备");
      return false;
    }
    const vts_rtc::vision::ViewControlEncodeResult encoded =
        vts_rtc::vision::EncodeViewControl(video_view_control_seq_++,
                                           enable_view);
    if (!encoded) {
      AppendLog(std::string("画面切换请求编码失败：") +
                encoded.error_message);
      return false;
    }

    const RtcErrorCode code = RtcSendData(
        target, vts_rtc::vision::kVideoViewControlChannelLabel,
        reinterpret_cast<const char*>(encoded.payload.data()),
        encoded.payload.size());
    if (code != RtcErrorCode::OK) {
      AppendLogWithCode("RtcSendData(video.view_control.v1)", code);
      return false;
    }

    video_view_state_.Set(target, enable_view);
    video_view_frame_thresholds_[target] = remote_video_frame_seq_.load();
    std::ostringstream oss;
    oss << "Video view control sent to " << target
        << " enable_view=" << vts_rtc::vision::ViewModeText(enable_view);
    AppendLog(oss.str());
    return true;
  }

  using VideoFramesByTile =
      std::map<rtc_console::VideoTileId, std::shared_ptr<VideoFrameView>>;

  struct VideoSessionSnapshot {
    RtcSessionId remote_sessionid = 0;
    std::string device_id;
    bool identity_conflict = false;
    vts_rtc::vision::ViewMode mode = vts_rtc::vision::ViewMode::Binocular;
    VideoFramesByTile frames_by_tile;
    std::shared_ptr<VideoFrameView> surround_grid;
  };

  std::map<RtcSessionId, VideoSessionSnapshot> displayed_video_sessions_;
  std::map<RtcSessionId, ImVec2> surround_window_positions_;

  std::vector<VideoSessionSnapshot> SnapshotVideoSessions() {
    std::map<RtcSessionId, VideoFramesByTile> frames_by_session;
    std::map<RtcSessionId, std::shared_ptr<VideoFrameView>> grids;
    {
      std::lock_guard<std::mutex> lock(video_mutex_);
      for (const auto& item : remote_video_frames_by_source_) {
        if (!item.second) {
          continue;
        }
        rtc_console::VideoTileId tile;
        const auto sessionid = item.second->remote_sessionid;
        frames_by_session[sessionid];
        const auto threshold = video_view_frame_thresholds_.find(sessionid);
        if (threshold != video_view_frame_thresholds_.end() &&
            item.second->frame_seq <= threshold->second) {
          continue;
        }
        const auto mode = video_view_state_.Get(sessionid);
        if (item.second->source_id == "surround_grid") {
          if (mode == vts_rtc::vision::ViewMode::Binocular ||
              mode == vts_rtc::vision::ViewMode::Surround) {
            grids[sessionid] = item.second;
          }
          continue;
        }
        if (!VideoTileForSourceId(item.second->source_id, &tile)) {
          continue;
        }
        if (tile == rtc_console::VideoTileId::Stereo) {
          if (mode != vts_rtc::vision::ViewMode::Binocular) continue;
        } else if (static_cast<uint32_t>(mode) != static_cast<uint32_t>(tile) + 2) {
          continue;
        }
        frames_by_session[item.second->remote_sessionid][tile] = item.second;
      }
    }

    std::vector<VideoSessionSnapshot> sessions;
    for (const auto& item : frames_by_session) {
      VideoSessionSnapshot session;
      session.remote_sessionid = item.first;
      session.mode = video_view_state_.Get(item.first);
      session.frames_by_tile = item.second;
      session.surround_grid = grids[item.first];
      const bool ready = session.mode == vts_rtc::vision::ViewMode::Binocular
          ? session.surround_grid && session.frames_by_tile.count(
                rtc_console::VideoTileId::Stereo) != 0
          : session.mode == vts_rtc::vision::ViewMode::Surround
              ? static_cast<bool>(session.surround_grid)
              : !session.frames_by_tile.empty();
      const auto previous = displayed_video_sessions_.find(item.first);
      if (ready) {
        displayed_video_sessions_[item.first] = session;
      } else if (previous != displayed_video_sessions_.end()) {
        session = previous->second;
      }
      sessions.push_back(session);
    }
    for (auto previous = displayed_video_sessions_.begin();
         previous != displayed_video_sessions_.end();) {
      if (frames_by_session.count(previous->first) == 0) {
        surround_window_positions_.erase(previous->first);
        previous = displayed_video_sessions_.erase(previous);
      } else {
        ++previous;
      }
    }

    const auto slots = SnapshotDeviceSlots();
    std::vector<VideoSessionSnapshot> fixed_sessions(4);
    for (size_t index = 0; index < slots.size(); ++index) {
      const auto found = std::find_if(sessions.begin(), sessions.end(),
          [&slots, index](const VideoSessionSnapshot& session) {
            return slots[index].session_id != 0 &&
                   session.remote_sessionid == slots[index].session_id;
          });
      if (found != sessions.end()) fixed_sessions[index] = *found;
      fixed_sessions[index].remote_sessionid = slots[index].session_id;
      fixed_sessions[index].device_id = slots[index].device_id;
      fixed_sessions[index].identity_conflict = slots[index].conflict;
    }
    return fixed_sessions;
  }

  const std::shared_ptr<VideoFrameView>* FindVideoFrame(
      const VideoFramesByTile& frames,
      rtc_console::VideoTileId tile) const {
    const auto it = frames.find(tile);
    return it == frames.end() ? nullptr : &it->second;
  }

  float StereoAspect(const VideoFramesByTile& frames) const {
    const std::shared_ptr<VideoFrameView>* frame =
        FindVideoFrame(frames, rtc_console::VideoTileId::Stereo);
    if (frame != nullptr && *frame && (*frame)->width > 0 &&
        (*frame)->height > 0) {
      return static_cast<float>((*frame)->width) /
             static_cast<float>((*frame)->height);
    }
    return 32.0f / 9.0f;
  }

  void DrawVideoPanel(const UiLayout& layout, bool immersive = false) {
    const ImGuiWindowFlags window_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::SetNextWindowPos(layout.video_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(layout.video_size, ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
        immersive ? ImVec2(2, 2) : ImVec2(16, 14));
    ImGui::Begin("Driving Monitor", nullptr, window_flags |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const std::vector<VideoSessionSnapshot> sessions = SnapshotVideoSessions();
    if (!immersive) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("驾驶监看");
      ImGui::SameLine();
      const auto online = std::count_if(sessions.begin(), sessions.end(),
          [](const VideoSessionSnapshot& session) { return session.remote_sessionid != 0; });
      ImGui::TextDisabled("%d / 4 在线", static_cast<int>(online));
      const float actions_width = ImGui::CalcTextSize("操作全屏监看").x +
          ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x;
      ImGui::SameLine(std::max(ImGui::GetCursorPosX(), layout.video_size.x -
          ImGui::GetStyle().WindowPadding.x - actions_width));
      if (ImGui::Button("操作")) ImGui::OpenPopup("MonitorHelp");
      if (ImGui::BeginPopup("MonitorHelp")) {
        ImGui::Checkbox("显示设备状态面板", &show_video_status_);
        ImGui::Separator();
        ImGui::Text("选择设备：%s / %s / %s / %s",
            ActionKeyLabel("select_1").c_str(), ActionKeyLabel("select_2").c_str(),
            ActionKeyLabel("select_3").c_str(), ActionKeyLabel("select_4").c_str());
        ImGui::Text("接管：%s    急停：%s", ActionKeyLabel("takeover").c_str(),
            ActionKeyLabel("emergency_stop").c_str());
        ImGui::Text("退出接管：%s", ActionKeyLabel("release_takeover").c_str());
        ImGui::Text("切换双目／环视：%s", ActionKeyLabel("toggle_view").c_str());
        ImGui::TextDisabled("双击视频画面可单路全屏观看");
        ImGui::EndPopup();
      }
      ImGui::SameLine();
      if (ui::PrimaryButton("全屏监看")) OpenFullscreenMonitor();
      ImGui::Spacing();
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 panel_avail = ImGui::GetContentRegionAvail();
    const auto selected_session = std::find_if(
      sessions.begin(), sessions.end(),
      [this](const VideoSessionSnapshot& session) {
          return session.remote_sessionid == viewed_session_;
      });
    const bool focus_takeover = viewed_session_ != 0 &&
      selected_session != sessions.end();
    const int columns = 2;
    const int rows = std::max(2,
        static_cast<int>((sessions.size() + static_cast<size_t>(columns) - 1) /
               static_cast<size_t>(columns)));
    const float cell_width = std::max(
        1.0f, (panel_avail.x -
               style.ItemSpacing.x * static_cast<float>(columns - 1)) /
                  static_cast<float>(columns));
    const float cell_height = std::max(
        1.0f, (panel_avail.y -
               style.ItemSpacing.y * static_cast<float>(rows - 1)) /
                  static_cast<float>(rows));
    const ImVec2 grid_origin = ImGui::GetCursorScreenPos();

    const size_t slot_count = std::max(size_t(4), sessions.size());
    for (size_t i = 0; i < slot_count; ++i) {
      if (focus_takeover &&
          (i >= sessions.size() || sessions[i].remote_sessionid != selected_session->remote_sessionid)) {
        continue;
      }
      const int column = focus_takeover ? 0 : static_cast<int>(i % static_cast<size_t>(columns));
      const int row = focus_takeover ? 0 : static_cast<int>(i / static_cast<size_t>(columns));
      ImGui::SetCursorScreenPos(ImVec2(
          grid_origin.x +
              static_cast<float>(column) * (cell_width + style.ItemSpacing.x),
          grid_origin.y +
              static_cast<float>(row) * (cell_height + style.ItemSpacing.y)));
      const auto& session = sessions[i];
      const ImVec2 card_origin = ImGui::GetCursorScreenPos();
      const ImVec2 card_size = focus_takeover ? panel_avail : ImVec2(cell_width, cell_height);
      const float card_header = std::min(immersive ? 28.0f : 34.0f, card_size.y * 0.3f);
      const ImVec2 device_origin(card_origin.x + 1, card_origin.y + card_header);
      const ImVec2 device_size(std::max(1.0f, card_size.x - 2),
          std::max(1.0f, card_size.y - card_header - 1));
      const bool has_video = session.remote_sessionid != 0 &&
          (!session.frames_by_tile.empty() || session.surround_grid);
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      const bool selected_card = session.remote_sessionid != 0 &&
          session.remote_sessionid == viewed_session_;
      const ImVec2 card_end(card_origin.x + card_size.x, card_origin.y + card_size.y);
      draw_list->AddRectFilled(card_origin, card_end, IM_COL32(20, 27, 35, 255));
      draw_list->AddRect(card_origin, card_end, selected_card
          ? IM_COL32(61, 199, 173, 210) : IM_COL32(48, 63, 78, 255));
      draw_list->PushClipRect(card_origin, ImVec2(card_end.x, device_origin.y), true);
      const float label_y = card_origin.y + (card_header - ImGui::GetTextLineHeight()) * 0.5f;
      const std::string slot_label = "0" + std::to_string(i + 1);
      draw_list->AddText(ImVec2(card_origin.x + 12, label_y),
          IM_COL32(116, 136, 154, 255), slot_label.c_str());
      const char* status = session.identity_conflict ? "标识冲突"
          : has_video ? "视频在线" : session.remote_sessionid != 0 ? "设备在线" : "设备离线";
      const ImU32 status_color = session.identity_conflict ? IM_COL32(245, 184, 97, 255)
          : session.remote_sessionid != 0 ? IM_COL32(61, 199, 173, 255)
          : IM_COL32(123, 142, 160, 255);
      const float status_x = card_end.x - ImGui::CalcTextSize(status).x - 12;
      const float status_y = label_y + ImGui::GetTextLineHeight() * 0.5f;
      draw_list->AddRectFilled(ImVec2(status_x - 13, status_y - 3),
          ImVec2(status_x - 7, status_y + 3), status_color);
      draw_list->AddText(ImVec2(status_x, label_y), status_color, status);
      draw_list->PushClipRect(ImVec2(card_origin.x + 42, card_origin.y),
          ImVec2(std::max(card_origin.x + 42, status_x - 22), device_origin.y), true);
      draw_list->AddText(ImVec2(card_origin.x + 42, label_y),
          IM_COL32(225, 235, 243, 255), session.device_id.c_str());
      draw_list->PopClipRect();
      draw_list->PopClipRect();
      ImGui::SetCursorScreenPos(device_origin);
      if (has_video) {
        DrawVideoComposite(session, device_size);
      } else {
        draw_list->PushClipRect(device_origin,
            ImVec2(device_origin.x + device_size.x, device_origin.y + device_size.y), true);
        const float center_x = device_origin.x + device_size.x * 0.5f;
        const float center_y = device_origin.y + device_size.y * 0.5f;
        if (device_size.y > 110) {
          draw_list->AddRect(ImVec2(center_x - 17, center_y - 39),
              ImVec2(center_x + 11, center_y - 18), IM_COL32(78, 101, 121, 255), 0, 0, 1.5f);
          draw_list->AddTriangle(ImVec2(center_x + 12, center_y - 33),
              ImVec2(center_x + 21, center_y - 38), ImVec2(center_x + 21, center_y - 19),
              IM_COL32(78, 101, 121, 255), 1.5f);
        }
        const char* empty_text = session.identity_conflict ? "设备标识冲突"
            : session.remote_sessionid == 0 ? "等待设备连接" : "等待视频画面";
        const ImVec2 text_size = ImGui::CalcTextSize(empty_text);
        draw_list->AddText(ImVec2(center_x - text_size.x * 0.5f, center_y - 5),
            IM_COL32(147, 166, 184, 255), empty_text);
        draw_list->PopClipRect();
      }
      const bool takeover = vehicle_takeover_active_ &&
          session.remote_sessionid != 0 &&
          session.remote_sessionid == vehicle_control_targets_.selected_target();
      EdgeFeedbackView feedback;
      bool has_feedback = false;
      {
        std::lock_guard<std::mutex> lock(edge_feedback_mutex_);
        const auto found = edge_feedback_by_session_.find(session.remote_sessionid);
        if (found != edge_feedback_by_session_.end()) {
          feedback = found->second;
          has_feedback = true;
        }
      }
      const auto ready_targets = vehicle_control_targets_.AvailableTargets();
      const bool ready = session.remote_sessionid != 0 &&
          std::find(ready_targets.begin(), ready_targets.end(),
                    session.remote_sessionid) != ready_targets.end();
      std::ostringstream feedback_age;
      if (has_feedback) {
        feedback_age << std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - feedback.updated_at).count()
                    << " ms";
      } else {
        feedback_age << "-";
      }
      const float badge_width = std::max(1.0f, (device_size.x - 20.0f) * 0.5f);
      draw_list->PushClipRect(device_origin,
          ImVec2(device_origin.x + device_size.x, device_origin.y + device_size.y), true);
        const bool selected = session.remote_sessionid != 0 &&
          session.remote_sessionid == viewed_session_;
        if ((selected && show_video_status_) || takeover) {
        const float row_height = ImGui::GetFontSize() + 7.0f;
        const float panel_height = row_height * 9.0f + 28.0f;
        const float panel_scale = std::min(1.0f, std::min(
          badge_width / 200.0f,
          std::max(1.0f, device_size.y - 12.0f) / panel_height));
        const float panel_width = 200.0f * panel_scale;
        const ImVec2 panel_origin(device_origin.x + device_size.x - panel_width - 6.0f,
                    device_origin.y + 6.0f);
        const ImVec2 panel_end(panel_origin.x + panel_width,
                   panel_origin.y + panel_height * panel_scale);
        const ImU32 muted = IM_COL32(160, 168, 176, 255);
        const ImU32 normal = IM_COL32(235, 239, 242, 255);
        const ImU32 green = IM_COL32(107, 218, 154, 255);
        const ImU32 warning = IM_COL32(245, 187, 91, 255);
        const ImU32 danger = IM_COL32(255, 115, 115, 255);
        const ImU32 blue = IM_COL32(100, 190, 255, 255);
        draw_list->AddRectFilled(panel_origin, panel_end, IM_COL32(17, 20, 24, 72));
        draw_list->AddRect(panel_origin, panel_end, IM_COL32(110, 122, 134, 45));
        const auto panel_text = [&](const char* text, float top, bool right,
                      ImU32 color, float inset) {
        const float available = std::max(1.0f, 200.0f - inset - 12.0f);
        const float text_scale = std::min(1.0f,
          available / std::max(1.0f, ImGui::CalcTextSize(text).x));
        const float font_size = ImGui::GetFontSize() * panel_scale * text_scale;
        const float width = ImGui::CalcTextSize(text).x * panel_scale * text_scale;
        draw_list->AddText(ImGui::GetFont(), font_size,
          ImVec2(right ? panel_end.x - 12.0f * panel_scale - width
                 : panel_origin.x + inset * panel_scale,
               panel_origin.y + top * panel_scale), color, text);
        };
        const ImU32 connection_color = ready ? green : danger;
        const float connection_y = panel_origin.y +
            (12.0f + ImGui::GetFontSize() * 0.5f) * panel_scale;
        draw_list->AddRectFilled(
            ImVec2(panel_origin.x + 12.0f * panel_scale, connection_y - 3.0f * panel_scale),
            ImVec2(panel_origin.x + 18.0f * panel_scale, connection_y + 3.0f * panel_scale),
            connection_color);
        panel_text(ready ? "控制链路就绪" : "控制链路不可用",
             12.0f, false, connection_color, 25.0f);
          panel_text(takeover ? "接管中" : "待命", 12.0f + row_height,
               false, takeover ? blue : muted, 12.0f);
        const float divider_y = panel_origin.y + (12.0f + row_height * 2.0f) * panel_scale;
        draw_list->AddLine(ImVec2(panel_origin.x + 12.0f * panel_scale, divider_y),
          ImVec2(panel_end.x - 12.0f * panel_scale, divider_y),
          IM_COL32(110, 122, 134, 70));
        const std::string age = feedback_age.str();
        const bool brake_requested = takeover && vehicle_input_.emergency_stop;
        const std::string throttle =
          std::to_string(static_cast<int>(vehicle_throttle_ * 100.0f + 0.5f)) + "%";
        const auto steering = CurrentVehicleDriveCommand().steering_direction;
        const char* steering_text = !takeover ? "-"
          : steering == vts_rtc::vehicle::SteeringDirection::Left ? "左转"
          : steering == vts_rtc::vehicle::SteeringDirection::Right ? "右转" : "回中";
        double video_delay_ms = -1;
        {
          std::lock_guard<std::mutex> lock(stats_mutex_);
          for (const auto& item : net_stats_) {
            const auto& stats = item.second;
            if (stats.input && stats.session_id == session.remote_sessionid &&
                stats.delay.estimated_receive_ms >= 0) {
              video_delay_ms = std::max(video_delay_ms, stats.delay.estimated_receive_ms);
            }
          }
        }
        std::ostringstream video_delay;
        if (video_delay_ms >= 0) {
          video_delay << std::fixed << std::setprecision(1) << video_delay_ms << " ms";
        } else {
          video_delay << "--";
        }
        const std::string video_delay_text = video_delay.str();
        const char* names[] = {"档位", "保护状态", "油门设定", "方向盘", "制动输入", "反馈间隔", "视频延迟"};
        const char* values[] = {
          has_feedback ? VehicleGearText(feedback.state.active_gear) : "-",
          !has_feedback ? "未知" : feedback.state.watchdog_stopped ? "保护已触发" : "正常",
          throttle.c_str(),
          steering_text,
          brake_requested ? "已施加" : "已释放",
          age.c_str(), video_delay_text.c_str()};
        const ImU32 colors[] = {normal,
          !has_feedback ? muted : feedback.state.watchdog_stopped ? warning : green,
          takeover ? blue : muted,
          takeover ? blue : muted,
          brake_requested ? warning : muted, muted,
          video_delay_ms >= 0 ? normal : muted};
        for (size_t row = 0; row < 7; ++row) {
        const float top = 20.0f + row_height * static_cast<float>(row + 2);
        panel_text(names[row], top, false, muted, 12.0f);
        if (row == 3) {
          const float track_left = panel_origin.x + 112.0f * panel_scale;
          const float track_right = panel_end.x - 12.0f * panel_scale;
          const float track_center = (track_left + track_right) * 0.5f;
          const float track_y = panel_origin.y +
              (top + ImGui::GetFontSize() * 0.5f) * panel_scale;
          const float tick_height = 5.0f * panel_scale;
          draw_list->AddRectFilled(
              ImVec2(track_left, track_y - 2.0f * panel_scale),
              ImVec2(track_right, track_y + 2.0f * panel_scale),
              IM_COL32(160, 168, 176, 90));
          for (const float tick_x : {track_left, track_center, track_right}) {
            draw_list->AddLine(ImVec2(tick_x, track_y - tick_height),
                ImVec2(tick_x, track_y + tick_height),
                tick_x == track_center ? normal : muted,
                std::max(1.0f, panel_scale));
          }
          if (takeover) {
            const float cursor_x = track_center +
              static_cast<float>(steering_wheel_angle_deg_ / steering_wheel_range_deg_) *
              (track_right - track_left);
            draw_list->AddRectFilled(
                ImVec2(cursor_x - 2.0f * panel_scale, track_y - 7.0f * panel_scale),
                ImVec2(cursor_x + 2.0f * panel_scale, track_y + 7.0f * panel_scale),
                blue);
          }
        } else {
          panel_text(values[row], top, true, colors[row], 112.0f);
        }
        }
      }
      draw_list->PopClipRect();
    }
    ImGui::SetCursorScreenPos(grid_origin);
    ImGui::Dummy(ImVec2(std::max(1.0f, panel_avail.x),
                        std::max(1.0f, panel_avail.y)));
    if (immersive && ActionPressed("escape")) {
      ExitFullscreenView();
    } else if (!immersive && !fullscreen_video_.active() && ActionPressed("escape", true)) {
      for (const auto& session : sessions) {
        if (video_view_state_.Get(session.remote_sessionid) >= vts_rtc::vision::ViewMode::SurroundFront) {
          SendVideoViewControl(vts_rtc::vision::ViewMode::Binocular, session.remote_sessionid);
        }
      }
    }

    if (immersive) DrawFullscreenToolbar();
    ImGui::End();
    ImGui::PopStyleVar();
  }

  void DrawVideoComposite(const VideoSessionSnapshot& session,
                          const ImVec2& requested_size) {
    const bool takeover = vehicle_takeover_active_ &&
        session.remote_sessionid == vehicle_control_targets_.selected_target();
    if (!takeover) {
      DrawVideoCompositeContent(session, requested_size);
      return;
    }

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(1.0f, requested_size.x),
                      std::max(1.0f, requested_size.y));
    const float inset = std::min(8.0f,
        std::max(0.0f, (std::min(size.x, size.y) - 1.0f) * 0.5f));
    const ImVec2 video_max(origin.x + size.x, origin.y + size.y);
    DrawVideoCompositeContent(session, requested_size);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    for (int layer = 0; layer < 8; ++layer) {
      const float fraction = static_cast<float>(layer) / 8.0f;
      const float offset = inset * fraction + inset / 16.0f;
      const int alpha = static_cast<int>(255.0f * (1.0f - fraction));
      draw_list->AddRect(
          ImVec2(origin.x + offset, origin.y + offset),
          ImVec2(video_max.x - offset, video_max.y - offset),
          IM_COL32(45, 150, 255, alpha), 0.0f, 0,
          std::max(0.5f, inset / 8.0f));
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(size);
  }

  void DrawVideoCompositeContent(const VideoSessionSnapshot& session,
                                const ImVec2& requested_size) {
    const ImVec2 size(std::max(1.0f, requested_size.x),
                      std::max(1.0f, requested_size.y));
    const auto mode = session.mode;
    const bool binocular_mode = mode ==
        vts_rtc::vision::ViewMode::Binocular;
    if (mode >= vts_rtc::vision::ViewMode::SurroundFront &&
      mode <= vts_rtc::vision::ViewMode::SurroundRight) {
      rtc_console::VideoTilePlacement placement;
      placement.tile = static_cast<rtc_console::VideoTileId>(
        static_cast<uint32_t>(mode) - 2);
      placement.rect = rtc_console::VideoRect{0, 0, size.x, size.y};
      ImGui::PushID(static_cast<int>(session.remote_sessionid));
      const ImVec2 origin = ImGui::GetCursorScreenPos();
      DrawVideoTile(session, placement, origin, false);
      ImGui::SetCursorScreenPos(origin);
      ImGui::Dummy(size);
      ImGui::PopID();
      return;
    }
    rtc_console::VideoCompositeLayout composite_layout =
        rtc_console::ComputeVideoCompositeLayout(
            binocular_mode, size.x, size.y,
            StereoAspect(session.frames_by_tile));

    ImGui::PushID(static_cast<int>(session.remote_sessionid));
    const ImVec2 canvas_min = ImGui::GetCursorScreenPos();
    if (binocular_mode) {
      auto& bounds = composite_layout.picture_in_picture_bounds;
      const float max_x = std::max(0.0f, size.x - bounds.width - 3.0f);
      const float max_y = std::max(0.0f, size.y - bounds.height - 3.0f);
      const float min_x = std::min(3.0f, max_x);
      const float min_y = std::min(3.0f, max_y);
      const float range_x = max_x - min_x;
      const float range_y = max_y - min_y;
      const auto saved = surround_window_positions_.find(session.remote_sessionid);
      float next_x = saved == surround_window_positions_.end()
          ? bounds.x : min_x + saved->second.x * range_x;
      float next_y = saved == surround_window_positions_.end()
          ? bounds.y : min_y + saved->second.y * range_y;
      ImGui::SetCursorScreenPos(ImVec2(canvas_min.x + next_x,
                                      canvas_min.y + next_y));
      ImGui::InvisibleButton("surround_window_drag",
                             ImVec2(bounds.width, bounds.height));
      if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
      }
      if (ImGui::IsItemActive() &&
          ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        next_x += ImGui::GetIO().MouseDelta.x;
        next_y += ImGui::GetIO().MouseDelta.y;
        next_x = std::max(min_x, std::min(max_x, next_x));
        next_y = std::max(min_y, std::min(max_y, next_y));
        surround_window_positions_[session.remote_sessionid] = ImVec2(
            range_x > 0.0f ? (next_x - min_x) / range_x : 0.0f,
            range_y > 0.0f ? (next_y - min_y) / range_y : 0.0f);
      }
      next_x = std::max(min_x, std::min(max_x, next_x));
      next_y = std::max(min_y, std::min(max_y, next_y));
      const float offset_x = next_x - bounds.x;
      const float offset_y = next_y - bounds.y;
      for (auto& placement : composite_layout.placements) {
        if (placement.picture_in_picture) {
          placement.rect.x += offset_x;
          placement.rect.y += offset_y;
        }
      }
      bounds.x = next_x;
      bounds.y = next_y;
    }
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(canvas_min,
                            ImVec2(canvas_min.x + size.x,
                                   canvas_min.y + size.y),
                            IM_COL32(0, 0, 0, 255));

    for (const rtc_console::VideoTilePlacement& placement :
         composite_layout.placements) {
      if (!placement.picture_in_picture) {
        DrawVideoTile(session, placement, canvas_min, !binocular_mode);
      }
    }

    const rtc_console::VideoRect& pip =
        composite_layout.picture_in_picture_bounds;
    const ImVec2 pip_min(canvas_min.x + pip.x, canvas_min.y + pip.y);
    const ImVec2 pip_max(pip_min.x + pip.width, pip_min.y + pip.height);
    if (pip.width > 0 && pip.height > 0) {
      draw_list->AddRectFilled(ImVec2(pip_min.x - 3.0f, pip_min.y - 3.0f),
                             ImVec2(pip_max.x + 3.0f, pip_max.y + 3.0f),
                             IM_COL32(8, 8, 10, 245));
    draw_list->AddRect(ImVec2(pip_min.x - 3.0f, pip_min.y - 3.0f),
                       ImVec2(pip_max.x + 3.0f, pip_max.y + 3.0f),
                       IM_COL32(220, 220, 220, 230), 0.0f, 0, 2.0f);
              }

    for (const rtc_console::VideoTilePlacement& placement :
         composite_layout.placements) {
      if (placement.picture_in_picture) {
        DrawVideoTile(session, placement, canvas_min, true);
      }
    }

    draw_list->AddRect(canvas_min,
                       ImVec2(canvas_min.x + size.x, canvas_min.y + size.y),
               session.remote_sessionid == vehicle_control_targets_.selected_target()
                 ? IM_COL32(45, 190, 145, 255) : IM_COL32(80, 80, 80, 255));
    ImGui::SetCursorScreenPos(canvas_min);
    ImGui::Dummy(size);
    ImGui::PopID();
  }

  void DrawVideoTile(const VideoSessionSnapshot& session,
                     const rtc_console::VideoTilePlacement& placement,
                     const ImVec2& canvas_min,
                     bool compact_mode) {
    const ImVec2 tile_size(std::max(1.0f, placement.rect.width),
                           std::max(1.0f, placement.rect.height));
    ImGui::SetCursorScreenPos(
        ImVec2(canvas_min.x + placement.rect.x,
               canvas_min.y + placement.rect.y));
    const std::shared_ptr<VideoFrameView>* frame =
        FindVideoFrame(session.frames_by_tile, placement.tile);
    const auto mode = session.mode;
    const bool surround_tile = placement.tile != rtc_console::VideoTileId::Stereo;
    const bool grid_mode = mode == vts_rtc::vision::ViewMode::Binocular ||
                           mode == vts_rtc::vision::ViewMode::Surround;
    if (surround_tile && grid_mode && session.surround_grid) {
      const int index = static_cast<int>(placement.tile) - 1;
      const ImVec2 uv_min((index % 2) * 0.5f, (index / 2) * 0.5f);
      DrawVideoFrameBox(*session.surround_grid, tile_size, false, true,
                        uv_min, ImVec2(uv_min.x + 0.5f, uv_min.y + 0.5f),
                        VideoSourceIdForTile(placement.tile));
    } else if (frame != nullptr && *frame) {
      DrawVideoFrameBox(**frame, tile_size, false, compact_mode,
                        ImVec2(0, 0), ImVec2(1, 1), nullptr);
    } else {
      DrawMissingVideoFrame(session.remote_sessionid, placement.tile, tile_size);
    }
  }

  void DrawMissingVideoFrame(RtcSessionId remote_sessionid,
                             rtc_console::VideoTileId tile,
                             const ImVec2& requested_size) {
    const ImVec2 size(std::max(1.0f, requested_size.x),
                      std::max(1.0f, requested_size.y));
    const char* source_id = VideoSourceIdForTile(tile);
    ImGui::PushID(static_cast<int>(remote_sessionid));
    ImGui::PushID(source_id);
    ImGui::Dummy(size);
    const ImVec2 box_min = ImGui::GetItemRectMin();
    const ImVec2 box_max = ImGui::GetItemRectMax();
    ImGui::PopID();
    ImGui::PopID();

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(box_min, box_max, IM_COL32(12, 12, 14, 255));
    draw_list->AddRect(box_min, box_max, IM_COL32(70, 70, 74, 255));
    const std::string source_name = source_id;
    const char* source_label = ui::SettingLabel(source_name);
    const ImVec2 text_size = ImGui::CalcTextSize(source_label);
    const ImVec2 text_pos(
        box_min.x + std::max(4.0f, (size.x - text_size.x) * 0.5f),
        box_min.y + std::max(4.0f, (size.y - text_size.y) * 0.5f));
    draw_list->PushClipRect(box_min, box_max, true);
    draw_list->AddText(text_pos, IM_COL32(150, 150, 155, 255), source_label);
    draw_list->PopClipRect();
  }

  void DrawVideoFrameBox(const VideoFrameView& frame,
                         const ImVec2& requested_box_size,
                         bool fullscreen_mode,
                         bool compact_mode = false,
                         ImVec2 uv_min = ImVec2(0, 0),
                         ImVec2 uv_max = ImVec2(1, 1),
                         const char* tile_label = nullptr) {
    const ImVec2 box_size(std::max(1.0f, requested_box_size.x),
                          std::max(1.0f, requested_box_size.y));

    ImGui::PushID(frame.stream_key.c_str());
    ImGui::PushID(tile_label ? tile_label : "frame");
    ImGui::Dummy(box_size);
    const ImVec2 box_min = ImGui::GetItemRectMin();
    const ImVec2 box_max = ImGui::GetItemRectMax();
    ImGui::PopID();
    ImGui::PopID();

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(box_min, box_max, IM_COL32(0, 0, 0, 255));

    const float title_padding = compact_mode ? 2.0f : 4.0f;
    const float title_height = video_debug_enabled_ ? std::min(box_size.y - 1.0f,
      ImGui::GetTextLineHeight() + title_padding * 2.0f) : 0.0f;
    const float image_area_height = std::max(1.0f, box_size.y - title_height);
    size_t source_width = frame.width, source_height = frame.height;
#if defined(_WIN32)
    UpdateTextureFromFrame(frame);
    const auto frozen_texture = video_textures_.find(frame.stream_key);
    if (frozen_texture != video_textures_.end() && frozen_texture->second.texture != 0) {
      // Resolution changes between decode callbacks must not change the layout
      // or shader map of a texture already used by this UI frame.
      source_width = static_cast<size_t>(frozen_texture->second.width);
      source_height = static_cast<size_t>(frozen_texture->second.height);
    }
#endif
    const bool stereo_single_eye = frame.source_id == kExternalVideoSource &&
        (uv_max.x <= 0.5f || uv_min.x >= 0.5f);
    bool render_lr_pixel_interleave =
        render_lr_pixel_interleave_ && frame.source_id == kExternalVideoSource && !stereo_single_eye;
#if defined(_WIN32)
    render_lr_pixel_interleave = render_lr_pixel_interleave && fisheye_renderer_.Error().empty();
#endif
    float draw_width = box_size.x;
    float draw_height = image_area_height;
    if (source_width > 0 && source_height > 0) {
      const float src_aspect =
          static_cast<float>(source_width) *
          (render_lr_pixel_interleave ? 0.5f : 1.0f) * (uv_max.x - uv_min.x) /
          (static_cast<float>(source_height) * (uv_max.y - uv_min.y));
      const float box_aspect = box_size.x / image_area_height;
      if (src_aspect > box_aspect) {
        draw_height = box_size.x / src_aspect;
      } else {
        draw_width = image_area_height * src_aspect;
      }
    }

    int render_width_pixels = 0;
    int render_height_pixels = 0;
    if (render_lr_pixel_interleave) {
      const ImGuiIO& io = ImGui::GetIO();
      const float fb_scale_x =
          io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
      const float fb_scale_y =
          io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
      render_width_pixels =
          std::max(1, static_cast<int>(std::lround(draw_width * fb_scale_x)));
      render_height_pixels =
          std::max(1, static_cast<int>(std::lround(draw_height * fb_scale_y)));
      draw_width = static_cast<float>(render_width_pixels) / fb_scale_x;
      draw_height = static_cast<float>(render_height_pixels) / fb_scale_y;
    }

#if !defined(_WIN32)
    UpdateTextureFromFrame(frame, render_lr_pixel_interleave,
                           render_width_pixels, render_height_pixels);
#endif

    const auto tex_it = video_textures_.find(frame.stream_key);
    if (tex_it == video_textures_.end() || tex_it->second.texture == 0) {
      draw_list->AddRect(box_min, box_max,
                 IM_COL32(80, 80, 80, 255));
      return;
    }

    const float offset_x = (box_size.x - draw_width) * 0.5f;
    const float offset_y = title_height + (image_area_height - draw_height) * 0.5f;
    const ImVec2 image_min(box_min.x + offset_x, box_min.y + offset_y);
    const ImVec2 image_max(image_min.x + draw_width, image_min.y + draw_height);
    const ImGuiIO& io = ImGui::GetIO();
    std::ostringstream render_state;
    render_state << std::fixed << std::setprecision(3)
                 << "sid=" << frame.remote_sessionid
                 << " source=" << frame.source_id
                 << " stream=" << frame.stream_key
                 << " tile=" << (tile_label ? tile_label : "frame")
                 << " decoded=" << frame.width << "x" << frame.height
                 << " aspect=" << (frame.height > 0
                     ? static_cast<double>(frame.width) / frame.height : 0.0)
                 << " box=" << box_min.x << "," << box_min.y << ","
                 << box_max.x << "," << box_max.y
                 << " image=" << image_min.x << "," << image_min.y << ","
                 << image_max.x << "," << image_max.y
                 << " draw=" << draw_width << "x" << draw_height
                 << " uv=" << uv_min.x << "," << uv_min.y << ","
                 << uv_max.x << "," << uv_max.y
                 << " source_crop_x=" << frame.width * uv_min.x << ","
                 << frame.width * uv_max.x
                 << " stereo_mid_x=" << frame.width / 2.0
                 << " framebuffer_scale=" << io.DisplayFramebufferScale.x
                 << "," << io.DisplayFramebufferScale.y
                 << " interleave=" << render_lr_pixel_interleave
                 << " render_pixels=" << render_width_pixels << "x"
                 << render_height_pixels
                 << " fullscreen=" << fullscreen_mode
                 << " compact=" << compact_mode
                 << " debug=" << video_debug_enabled_;
    const std::string render_key = frame.stream_key + ":" +
        (tile_label ? tile_label : "frame") +
        (fullscreen_mode ? ":fullscreen" : ":panel");
    const std::string state = render_state.str();
    auto& previous_state = video_render_log_states_[render_key];
    if (previous_state != state) {
      previous_state = state;
      const auto timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count();
      const std::string message = "[VideoRender] unix_ms=" +
          std::to_string(timestamp_ms) + " " + state;
      AppendLog(message);
      if (video_render_log_file_) {
        video_render_log_file_ << message << std::endl;
      } else if (!video_render_log_error_reported_) {
        video_render_log_error_reported_ = true;
        AppendLog("[VideoRender] cannot write rtc_console_video_render.log");
        std::cerr << "[VideoRender] cannot write rtc_console_video_render.log"
                  << std::endl;
      }
    }
    const bool image_hovered = ImGui::IsWindowHovered() &&
        ImGui::IsMouseHoveringRect(image_min, image_max);
    const bool show_image_hints = !fullscreen_mode && image_hovered &&
        draw_width > 100 && draw_height > 50;
    draw_list->PushClipRect(box_min, box_max, true);
#if defined(_WIN32)
    bool corrected_display = false;
    if (UseFisheyeForFrame(frame)) {
      corrected_display = DrawFisheyeFrame(frame, draw_list,
          (ImTextureID)(intptr_t)tex_it->second.texture,
          image_min, image_max, uv_min, uv_max, render_lr_pixel_interleave,
          tex_it->second.width, tex_it->second.height);
    } else if (render_lr_pixel_interleave) {
      // All Windows views sample the SAME original texture; interleaving never
      // mutates it, so a later fullscreen/eye draw cannot corrupt earlier draws.
      fisheye_renderer_.DrawImage(draw_list, (ImTextureID)(intptr_t)tex_it->second.texture,
          image_min, image_max, uv_min, uv_max, nullptr,
          static_cast<int>(tex_it->second.width / 2), tex_it->second.height, true);
    } else
#endif
    {
      draw_list->AddImage((ImTextureID)(intptr_t)tex_it->second.texture, image_min,
                          image_max, uv_min, uv_max);
    }
    DrawVisionDetectionOverlay(frame, image_min, image_max, draw_list,
#if defined(_WIN32)
                               render_lr_pixel_interleave,
#else
                               tex_it->second.uploaded_with_lr_interleave,
#endif
                               NormalizedRect{uv_min.x, uv_min.y,
                                              uv_max.x, uv_max.y});
#if defined(_WIN32)
    if ((show_image_hints || SteadyTimeMs() < fisheye_hint_until_ms_) &&
        (frame.source_id == kExternalVideoSource ||
        frame.source_id.find("surround_") == 0)) {
      const std::string label = (corrected_display ? "鱼眼矫正  " : "原始画面  ") +
          ActionKeyLabel("toggle_fisheye");
      const ImVec2 hint_min(image_min.x + 8, image_min.y + 8);
      const float padding_x = ImGui::GetStyle().FramePadding.x;
      const ImVec2 text_min(hint_min.x + padding_x, hint_min.y);
      const ImVec2 text_size = ImGui::CalcTextSize(label.c_str());
      draw_list->AddRectFilled(hint_min,
          ImVec2(text_min.x + text_size.x + padding_x, text_min.y + text_size.y),
          ImGui::GetColorU32(ImVec4(0.05f, 0.07f, 0.09f, 0.90f)),
          ImGui::GetStyle().FrameRounding);
      draw_list->AddText(text_min, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
    }
#endif
    draw_list->PopClipRect();
    draw_list->AddRect(box_min, box_max,
               IM_COL32(80, 80, 80, 255));

    if (image_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      // 同一帧会继续绘制新打开的全屏视图，不能将同一次双击当作退出。
      const bool can_open_eye = frame.source_id == kExternalVideoSource &&
          !render_lr_pixel_interleave && !stereo_single_eye;
      if (can_open_eye && (!fullscreen_mode || ImGui::GetFrameCount() > fullscreen_open_frame_)) {
        const float mouse_u = uv_min.x +
            (ImGui::GetIO().MousePos.x - image_min.x) / (image_max.x - image_min.x) *
            (uv_max.x - uv_min.x);
        const bool right_eye = mouse_u >= 0.5f;
        OpenFullscreenVideo(frame, ImVec2(right_eye ? 0.5f : 0.0f, uv_min.y),
            ImVec2(right_eye ? 1.0f : 0.5f, uv_max.y), right_eye ? "双目右眼" : "双目左眼");
      } else if (!fullscreen_mode) {
        OpenFullscreenVideo(frame, uv_min, uv_max, tile_label);
      } else if (ImGui::GetFrameCount() > fullscreen_open_frame_) {
        ExitFullscreenView();
      }
    }
    if (show_image_hints) {
      const ImVec2 cursor = ImGui::GetCursorScreenPos();
      ImGui::PushID(frame.stream_key.c_str());
      ImGui::PushID(tile_label ? tile_label : "frame");
      ImGui::SetCursorScreenPos(ImVec2(image_max.x - 68, image_min.y + 8));
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.05f, 0.07f, 0.09f, 0.90f));
      if (ImGui::SmallButton("全屏")) {
        OpenFullscreenVideo(frame, uv_min, uv_max, tile_label);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(frame.source_id == kExternalVideoSource && !render_lr_pixel_interleave
            ? "双击左眼或右眼可单独放大；此按钮全屏显示双目"
            : "双击画面也可全屏观看");
      }
      ImGui::PopStyleColor();
      ImGui::SetCursorScreenPos(cursor);
      ImGui::PopID();
      ImGui::PopID();
    }

    if (video_debug_enabled_) {
    std::ostringstream title;
    if (compact_mode) {
      const std::string source = tile_label ? tile_label : frame.source_id;
      title << ui::SettingLabel(source);
    } else {
      title << "对端=" << frame.remote_sessionid << "  " << ui::SettingLabel(frame.source_id)
            << "  " << frame.width << "x" << frame.height;
    }
    const std::string title_text = title.str();
    const ImVec2 overlay_max(box_max.x, box_min.y + title_height);
    draw_list->AddRectFilled(box_min, overlay_max, IM_COL32(24, 26, 28, 255));
    draw_list->PushClipRect(box_min, overlay_max, true);
    draw_list->AddText(
        ImVec2(box_min.x + title_padding, box_min.y + title_padding),
        IM_COL32(235, 235, 235, 255), title_text.c_str());
    draw_list->PopClipRect();

    }
  }

  bool DetectionToNormalizedRect(
      const fused::FusedTarget& detection,
      const VideoFrameView& frame,
      NormalizedRect* rect) const {
    const auto& camera = detection.camera_source_id();
    if (camera.empty() || !std::isfinite(detection.x()) ||
        !std::isfinite(detection.y()) || !std::isfinite(detection.width()) ||
        !std::isfinite(detection.height())) {
      return false;
    }
    const float left = std::clamp(detection.x(), 0.0f, 1.0f);
    const float top = std::clamp(detection.y(), 0.0f, 1.0f);
    const float right = std::clamp(detection.x() + detection.width(), 0.0f, 1.0f);
    const float bottom = std::clamp(detection.y() + detection.height(), 0.0f, 1.0f);
    if (right <= left || bottom <= top) {
      return false;
    }
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    if (frame.source_id == kExternalVideoSource) {
      if (camera != "front_left" && camera != "front_right") return false;
      scale_x = 0.5f;
      offset_x = camera == "front_right" ? 0.5f : 0.0f;
    } else if (frame.source_id == "surround_grid") {
      if (camera != "front" && camera != "rear" && camera != "left" &&
          camera != "right") return false;
      scale_x = scale_y = 0.5f;
      offset_x = (camera == "rear" || camera == "right") ? 0.5f : 0.0f;
      offset_y = (camera == "left" || camera == "right") ? 0.5f : 0.0f;
    } else if (frame.source_id != "surround_" + camera) {
      return false;
    }
    *rect = {offset_x + left * scale_x, offset_y + top * scale_y,
             offset_x + right * scale_x, offset_y + bottom * scale_y};
    return true;
  }

  bool NormalizedRectInImage(const NormalizedRect& source_rect,
                             const NormalizedRect& source_crop,
                             const ImVec2& image_min,
                             const ImVec2& image_max,
                             ImVec2* rect_min,
                             ImVec2* rect_max) const {
    if (!rect_min || !rect_max) {
      return false;
    }

    rtc_console::VideoRect mapped;
    if (!rtc_console::MapDetectionRectToImage(
            source_rect, source_crop,
            rtc_console::VideoRect{image_min.x, image_min.y,
                                   image_max.x - image_min.x,
                                   image_max.y - image_min.y}, &mapped)) {
      return false;
    }

    rect_min->x = mapped.x;
    rect_min->y = mapped.y;
    rect_max->x = mapped.x + mapped.width;
    rect_max->y = mapped.y + mapped.height;
    return true;
  }

  bool MapSideBySideRectToInterleavedEye(const NormalizedRect& source_rect,
                                         bool left_eye,
                                         NormalizedRect* eye_rect) const {
    if (!eye_rect || source_rect.right <= source_rect.left ||
        source_rect.bottom <= source_rect.top) {
      return false;
    }

    const float source_half_left = left_eye ? 0.0f : 0.5f;
    const float source_half_right = left_eye ? 0.5f : 1.0f;
    const float overlap_left = std::max(source_rect.left, source_half_left);
    const float overlap_right = std::min(source_rect.right, source_half_right);
    if (overlap_right <= overlap_left) {
      return false;
    }

    eye_rect->left = (overlap_left - source_half_left) * 2.0f;
    eye_rect->right = (overlap_right - source_half_left) * 2.0f;
    eye_rect->top = source_rect.top;
    eye_rect->bottom = source_rect.bottom;
    return eye_rect->right > eye_rect->left && eye_rect->bottom > eye_rect->top;
  }

  void DrawInterleavedFilledRect(ImDrawList* draw_list,
                                const ImVec2& area_min,
                                const ImVec2& area_max,
                                const ImVec2& image_min,
                                const ImVec2& image_max,
                                int column_phase,
                                ImU32 color) const {
    if (!draw_list || area_max.x <= area_min.x || area_max.y <= area_min.y ||
        image_max.x <= image_min.x || image_max.y <= image_min.y) {
      return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    const float fb_scale_x =
        io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
    const int first_column = std::max(
        0, static_cast<int>(std::floor((area_min.x - image_min.x) * fb_scale_x)));
    const int last_column = std::max(
        first_column,
        static_cast<int>(std::ceil((area_max.x - image_min.x) * fb_scale_x)));

    const float clipped_y_min = std::max(area_min.y, image_min.y);
    const float clipped_y_max = std::min(area_max.y, image_max.y);
    if (clipped_y_max <= clipped_y_min) {
      return;
    }

    const int phase = column_phase & 1;
    for (int column = first_column; column < last_column; ++column) {
      if ((column & 1) != phase) {
        continue;
      }

      const float column_min_x = image_min.x + static_cast<float>(column) / fb_scale_x;
      const float column_max_x =
          image_min.x + static_cast<float>(column + 1) / fb_scale_x;
      const float clipped_x_min =
          std::max(area_min.x, std::max(column_min_x, image_min.x));
      const float clipped_x_max =
          std::min(area_max.x, std::min(column_max_x, image_max.x));
      if (clipped_x_max <= clipped_x_min) {
        continue;
      }

      draw_list->AddRectFilled(ImVec2(clipped_x_min, clipped_y_min),
                               ImVec2(clipped_x_max, clipped_y_max), color);
    }
  }

  void DrawInterleavedRect(ImDrawList* draw_list,
                           const ImVec2& rect_min,
                           const ImVec2& rect_max,
                           const ImVec2& image_min,
                           const ImVec2& image_max,
                           int column_phase,
                           ImU32 color) const {
    if (!draw_list || rect_max.x <= rect_min.x || rect_max.y <= rect_min.y) {
      return;
    }

    const float thickness = 2.0f;
    DrawInterleavedFilledRect(
        draw_list, rect_min, ImVec2(rect_max.x, std::min(rect_max.y, rect_min.y + thickness)),
        image_min, image_max, column_phase, color);
    DrawInterleavedFilledRect(
        draw_list, ImVec2(rect_min.x, std::max(rect_min.y, rect_max.y - thickness)),
        rect_max, image_min, image_max, column_phase, color);
    DrawInterleavedFilledRect(
        draw_list, rect_min, ImVec2(std::min(rect_max.x, rect_min.x + thickness), rect_max.y),
        image_min, image_max, column_phase, color);
    DrawInterleavedFilledRect(
        draw_list, ImVec2(std::max(rect_min.x, rect_max.x - thickness), rect_min.y),
        rect_max, image_min, image_max, column_phase, color);
  }

  void DrawInterleavedText(ImDrawList* draw_list,
                           const ImVec2& text_pos,
                           ImU32 color,
                           const char* text,
                           const ImVec2& clip_min,
                           const ImVec2& clip_max,
                           const ImVec2& image_min,
                           const ImVec2& image_max,
                           int column_phase) const {
    if (!draw_list || !text || text[0] == '\0' || clip_max.x <= clip_min.x ||
        clip_max.y <= clip_min.y) {
      return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    const float fb_scale_x =
        io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
    const int first_column = std::max(
        0, static_cast<int>(std::floor((clip_min.x - image_min.x) * fb_scale_x)));
    const int last_column = std::max(
        first_column,
        static_cast<int>(std::ceil((clip_max.x - image_min.x) * fb_scale_x)));
    const int phase = column_phase & 1;

    for (int column = first_column; column < last_column; ++column) {
      if ((column & 1) != phase) {
        continue;
      }

      const float column_min_x = image_min.x + static_cast<float>(column) / fb_scale_x;
      const float column_max_x =
          image_min.x + static_cast<float>(column + 1) / fb_scale_x;
      const float clipped_x_min =
          std::max(clip_min.x, std::max(column_min_x, image_min.x));
      const float clipped_x_max =
          std::min(clip_max.x, std::min(column_max_x, image_max.x));
      const float clipped_y_min = std::max(clip_min.y, image_min.y);
      const float clipped_y_max = std::min(clip_max.y, image_max.y);
      if (clipped_x_max <= clipped_x_min || clipped_y_max <= clipped_y_min) {
        continue;
      }

      draw_list->PushClipRect(ImVec2(clipped_x_min, clipped_y_min),
                              ImVec2(clipped_x_max, clipped_y_max), true);
      draw_list->AddText(text_pos, color, text);
      draw_list->PopClipRect();
    }
  }

  void DrawDetectionLabel(ImDrawList* draw_list,
                          const ImVec2& image_min,
                          const ImVec2& image_max,
                          const ImVec2& rect_min,
                          ImU32 text_color,
                          ImU32 label_bg,
                          const char* label,
                          bool interleaved,
                          int column_phase) const {
    if (!draw_list || !label || label[0] == '\0') {
      return;
    }

    const ImVec2 text_size = ImGui::CalcTextSize(label);
    const ImVec2 label_min(
        rect_min.x, std::max(image_min.y, rect_min.y - text_size.y - 4.0f));
    const ImVec2 label_max(
        std::min(image_max.x, label_min.x + text_size.x + 6.0f),
        std::min(image_max.y, label_min.y + text_size.y + 4.0f));
    if (label_max.x <= label_min.x || label_max.y <= label_min.y) {
      return;
    }

    if (interleaved) {
      DrawInterleavedFilledRect(draw_list, label_min, label_max, image_min,
                                image_max, column_phase, label_bg);
      DrawInterleavedText(draw_list,
                          ImVec2(label_min.x + 3.0f, label_min.y + 2.0f),
                          text_color, label, label_min, label_max, image_min,
                          image_max, column_phase);
    } else {
      draw_list->AddRectFilled(label_min, label_max, label_bg);
      draw_list->AddText(ImVec2(label_min.x + 3.0f, label_min.y + 2.0f),
                         text_color, label);
    }
  }

  void DrawVisionDetectionOverlay(const VideoFrameView& frame,
                                  const ImVec2& image_min,
                                  const ImVec2& image_max,
                                  ImDrawList* draw_list,
                                  bool interleaved_overlay,
                                  const NormalizedRect& source_crop) {
    if (!draw_list) {
      return;
    }

    std::vector<std::shared_ptr<const fused::FusedSnapshot>> overlays;
    {
      std::lock_guard<std::mutex> lock(vision_detection_mutex_);
      const auto it = fused_detections_.find(frame.remote_sessionid);
      if (it != fused_detections_.end()) {
        overlays = it->second.GetOverlays(std::chrono::steady_clock::now());
      }
    }
    for (const auto& snapshot : overlays) {
      DrawFusedSnapshotOverlay(*snapshot, frame, image_min, image_max, draw_list,
                               interleaved_overlay, source_crop);
    }
  }

  void DrawFusedSnapshotOverlay(const fused::FusedSnapshot& snapshot,
                                const VideoFrameView& frame,
                                const ImVec2& image_min, const ImVec2& image_max,
                                ImDrawList* draw_list, bool interleaved_overlay,
                                const NormalizedRect& source_crop) {
    const ImU32 box_color = IM_COL32(0, 255, 102, 255);
    const ImU32 label_bg = IM_COL32(0, 0, 0, 190);
    for (const auto& detection : snapshot.targets()) {
      NormalizedRect source_rect;
      if (!DetectionToNormalizedRect(detection, frame, &source_rect)) {
        continue;
      }
      if (UseFisheyeForFrame(frame) && !RectifyDetectionRect(frame, &source_rect)) {
        continue;
      }

      char label[64] = {0};
      if (detection.has_3d()) {
        std::snprintf(label, sizeof(label), "cls %u  X %.1f Y %.1f m",
                      detection.class_id(), detection.position_x(), detection.position_y());
      } else {
        std::snprintf(label, sizeof(label), "cls %u %.1f%%",
                      detection.class_id(), detection.score() * 100.0);
      }

      if (interleaved_overlay) {
        for (int eye = 0; eye < 2; ++eye) {
          const bool left_eye = eye == 0;
          NormalizedRect eye_rect;
          if (!MapSideBySideRectToInterleavedEye(source_rect, left_eye,
                                                 &eye_rect)) {
            continue;
          }

          ImVec2 rect_min;
          ImVec2 rect_max;
          if (!NormalizedRectInImage(eye_rect, source_crop, image_min,
                                     image_max, &rect_min, &rect_max)) {
            continue;
          }

          const int column_phase = left_eye ? 0 : 1;
          DrawInterleavedRect(draw_list, rect_min, rect_max, image_min,
                              image_max, column_phase, box_color);
          DrawDetectionLabel(draw_list, image_min, image_max, rect_min,
                             box_color, label_bg, label, true, column_phase);
        }
      } else {
        ImVec2 rect_min;
        ImVec2 rect_max;
        if (!NormalizedRectInImage(source_rect, source_crop, image_min,
                                   image_max, &rect_min, &rect_max)) {
          continue;
        }

        draw_list->AddRect(rect_min, rect_max, box_color, 0.0f, 0, 2.0f);
        DrawDetectionLabel(draw_list, image_min, image_max, rect_min, box_color,
                           label_bg, label, false, 0);
      }
    }
  }

  void DrawFullscreenToolbar() {
    if (!fullscreen_video_.active()) return;
    const uint64_t now = SteadyTimeMs();
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
        (io.MousePos.y >= viewport->Pos.y && io.MousePos.y < viewport->Pos.y + 56)) {
      fullscreen_last_activity_ms_ = now;
    }
    if (!vehicle_takeover_active_ && now - fullscreen_last_activity_ms_ > 2500) return;
    const std::string status = vehicle_takeover_active_
        ? "正在接管：" + DeviceLabel(vehicle_control_targets_.selected_target())
        : fullscreen_video_.mode() == rtc_console::VideoFullscreenState::Mode::Monitor
            ? "全屏监看" : ui::SettingLabel(fullscreen_video_.label());
    const std::string exit_label = (fullscreen_video_.returns_to_stream() ? "返回双目  " :
        fullscreen_video_.returns_to_monitor() ? "返回监看  " : "退出全屏  ") +
        ActionKeyLabel("escape");
    const float width = ImGui::CalcTextSize(status.c_str()).x +
        ImGui::CalcTextSize(exit_label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2 +
        ImGui::GetStyle().ItemSpacing.x + 24;
    ImGui::SetCursorScreenPos(ImVec2(viewport->Pos.x + viewport->Size.x - width - 16,
        viewport->Pos.y + 12));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.05f, 0.07f, 0.09f, 0.90f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0);
    ImGui::BeginChild("##FullscreenToolbar", ImVec2(width, ImGui::GetFrameHeight() + 16),
        ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(vehicle_takeover_active_ ? ui::Warning() : ui::Muted(),
        "%s", status.c_str());
    ImGui::SameLine();
    if (ImGui::Button(exit_label.c_str())) ExitFullscreenView();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
  }

  void DrawFullscreenVideoOverlay() {
    if (fullscreen_video_.mode() != rtc_console::VideoFullscreenState::Mode::Stream) return;
    std::shared_ptr<VideoFrameView> frame;
    {
      std::lock_guard<std::mutex> lock(video_mutex_);
      const auto it = remote_video_frames_by_source_.find(fullscreen_video_.stream_key());
      if (it != remote_video_frames_by_source_.end()) frame = it->second;
    }
    if (!frame || !IsBoundSession(frame->remote_sessionid) || ActionPressed("escape")) {
      ExitFullscreenView();
      return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    if (focus_fullscreen_video_) {
      ImGui::SetNextWindowFocus();
      focus_fullscreen_video_ = false;
    }
    const auto crop = fullscreen_video_.crop();
    const std::string label = fullscreen_video_.label();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    if (ImGui::Begin("##VideoFullscreenOverlay", nullptr, flags)) {
      DrawVideoFrameBox(*frame, ImGui::GetContentRegionAvail(), true, false,
          ImVec2(crop.left, crop.top), ImVec2(crop.right, crop.bottom), label.c_str());
      DrawFullscreenToolbar();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
  }

  void OpenFullscreenMonitor() {
    fullscreen_video_.OpenMonitor();
    fullscreen_last_activity_ms_ = SteadyTimeMs();
    EnsureWindowFullscreen(true);
  }

  void OpenFullscreenVideo(const VideoFrameView& frame, ImVec2 uv_min,
                           ImVec2 uv_max, const char* tile_label) {
    if (!IsBoundSession(frame.remote_sessionid)) return;
    rtc_console::FullscreenVideoCrop crop;
    crop.left = uv_min.x;
    crop.top = uv_min.y;
    crop.right = uv_max.x;
    crop.bottom = uv_max.y;
    if (!fullscreen_video_.OpenStream(frame.stream_key, crop,
        tile_label ? tile_label : frame.source_id)) return;
    EnsureWindowFullscreen(true);
    focus_fullscreen_video_ = true;
    fullscreen_open_frame_ = ImGui::GetFrameCount();
    fullscreen_last_activity_ms_ = SteadyTimeMs();
  }

  void ExitFullscreenView() {
    fullscreen_video_.Back();
    focus_fullscreen_video_ = false;
    fullscreen_last_activity_ms_ = SteadyTimeMs();
    if (!fullscreen_video_.active()) EnsureWindowFullscreen(false);
  }

  void CloseFullscreenVideo() {
    fullscreen_video_.Reset();
    focus_fullscreen_video_ = false;
    EnsureWindowFullscreen(false);
  }

  void EnsureWindowFullscreen(bool enable) {
    if (!ui_window_) {
      return;
    }

    if (enable) {
      if (!fullscreen_video_window_forced_) {
        fullscreen_video_window_was_fullscreen_ = ui_window_->IsFullscreen();
      }

      if (fullscreen_video_window_forced_ || fullscreen_video_window_was_fullscreen_) {
        fullscreen_video_window_forced_ = true;
        return;
      }

      if (!ui_window_->SetFullscreen(true)) {
        AppendLog(std::string("SDL_SetWindowFullscreen(true) failed: ") +
                  SDL_GetError());
        fullscreen_video_window_forced_ = false;
        return;
      }
      fullscreen_video_window_forced_ = true;
      return;
    }

    if (!fullscreen_video_window_forced_) {
      fullscreen_video_window_was_fullscreen_ = false;
      return;
    }

    const bool should_restore_windowed = !fullscreen_video_window_was_fullscreen_;
    fullscreen_video_window_forced_ = false;
    fullscreen_video_window_was_fullscreen_ = false;
    if (!should_restore_windowed) {
      return;
    }

    if (!ui_window_->SetFullscreen(false)) {
      AppendLog(std::string("SDL_SetWindowFullscreen(false) failed: ") +
                SDL_GetError());
    }
  }

  const rtc_console::StereoFisheyeCalibration* SurroundFisheye(const std::string& camera) const {
#if defined(_WIN32)
    const auto found = surround_fisheye_calibrations_.find(camera);
    return found == surround_fisheye_calibrations_.end() ? nullptr : found->second.get();
#else
    return nullptr;
#endif
  }

  bool FisheyeMatchesFrame(const rtc_console::StereoFisheyeCalibration* calibration,
                           const VideoFrameView& frame, int columns, int rows) const {
#if defined(_WIN32)
    if (!calibration || columns <= 0 || rows <= 0) return false;
    size_t width = frame.width, height = frame.height;
    const auto texture = video_textures_.find(frame.stream_key);
    if (texture != video_textures_.end() && texture->second.texture != 0) {
      width = static_cast<size_t>(texture->second.width);
      height = static_cast<size_t>(texture->second.height);
    }
    if (width > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        width % columns != 0 || height % rows != 0) return false;
    return rtc_console::FisheyeResolutionMatches(*calibration,
        static_cast<int>(width / columns), static_cast<int>(height / rows));
#else
    return false;
#endif
  }

  bool UseFisheyeForFrame(const VideoFrameView& frame) const {
#if defined(_WIN32)
    if (!fisheye_renderer_.Error().empty() || frame.width == 0 || frame.height == 0) return false;
    if (frame.source_id == kExternalVideoSource)
      return render_fisheye_ && FisheyeMatchesFrame(fisheye_calibration_.get(), frame, 2, 1);
    if (!render_surround_fisheye_) return false;
    if (frame.source_id == "surround_grid") {
      for (const auto& calibration : surround_fisheye_calibrations_)
        if (FisheyeMatchesFrame(calibration.second.get(), frame, 2, 2)) return true;
      return false;
    }
    return frame.source_id.find("surround_") == 0 &&
        FisheyeMatchesFrame(SurroundFisheye(frame.source_id.substr(9)), frame, 1, 1);
#else
    return false;
#endif
  }

#if defined(_WIN32)
  bool DrawFisheyeFrame(const VideoFrameView& frame, ImDrawList* list, ImTextureID texture,
                       ImVec2 min, ImVec2 max, ImVec2 uv_min, ImVec2 uv_max, bool interleave,
                       int texture_width, int texture_height) {
    if (frame.source_id == kExternalVideoSource) {
      fisheye_renderer_.DrawImage(list, texture, min, max, uv_min, uv_max, fisheye_calibration_.get(),
          texture_width / 2, texture_height, interleave);
      return true;
    }
    if (frame.source_id != "surround_grid") {
      const auto* calibration = SurroundFisheye(frame.source_id.substr(9));
      if (!calibration || !rtc_console::FisheyeResolutionMatches(*calibration, texture_width, texture_height)) {
        list->AddImage(texture, min, max, uv_min, uv_max);
        return false;
      }
      fisheye_renderer_.DrawImage(list, texture, min, max, uv_min, uv_max, calibration,
          texture_width, texture_height, false, true);
      return true;
    }

    bool corrected = false;
    // Handle both a complete grid and a tile/fullscreen crop from that grid.
    // Geometry and texture coordinates remain in the original grid's space;
    // the shader maps into each camera's local space before applying K/D/new_K.
    for (int index = 0; index < 4; ++index) {
      const float left = (index % 2) * 0.5f, top = (index / 2) * 0.5f;
      const ImVec2 clipped_min(std::max(uv_min.x, left), std::max(uv_min.y, top));
      const ImVec2 clipped_max(std::min(uv_max.x, left + 0.5f), std::min(uv_max.y, top + 0.5f));
      if (clipped_min.x >= clipped_max.x || clipped_min.y >= clipped_max.y) continue;
      const auto position = [&](ImVec2 uv) {
        return ImVec2(min.x + (uv.x - uv_min.x) / (uv_max.x - uv_min.x) * (max.x - min.x),
                      min.y + (uv.y - uv_min.y) / (uv_max.y - uv_min.y) * (max.y - min.y));
      };
      const auto* calibration = SurroundFisheye(kSurroundCameraNames[index]);
      if (!calibration || !rtc_console::FisheyeResolutionMatches(*calibration,
          texture_width / 2, texture_height / 2)) {
        list->AddImage(texture, position(clipped_min), position(clipped_max), clipped_min, clipped_max);
        continue;
      }
      fisheye_renderer_.DrawImage(list, texture, position(clipped_min), position(clipped_max),
          clipped_min, clipped_max, calibration, texture_width / 2,
          texture_height / 2, false, true, {{left, top, left + 0.5f, top + 0.5f}});
      corrected = true;
    }
    return corrected;
  }
#endif

  bool RectifyDetectionRect(const VideoFrameView& frame, NormalizedRect* rect) const {
#if defined(_WIN32)
    const rtc_console::StereoFisheyeCalibration* selected = nullptr;
    int eye = 0;
    int columns = 1, rows = 1;
    double origin_x = 0, origin_y = 0, region_width = 1, region_height = 1;
    if (frame.source_id == kExternalVideoSource) {
      selected = fisheye_calibration_.get();
      eye = (rect->left + rect->right) * 0.5f >= 0.5f ? 1 : 0;
      region_width = 0.5;
      columns = 2;
      origin_x = eye * 0.5;
    } else if (frame.source_id == "surround_grid") {
      const int column = std::clamp(static_cast<int>(rect->left + rect->right), 0, 1);
      const int row = std::clamp(static_cast<int>(rect->top + rect->bottom), 0, 1);
      selected = SurroundFisheye(kSurroundCameraNames[row * 2 + column]);
      origin_x = column * 0.5; origin_y = row * 0.5;
      region_width = region_height = 0.5;
      columns = rows = 2;
    } else if (frame.source_id.find("surround_") == 0) {
      selected = SurroundFisheye(frame.source_id.substr(9));
    }
    // A missing camera calibration falls back to raw rendering and raw overlays.
    if (!FisheyeMatchesFrame(selected, frame, columns, rows)) return true;
    const auto& calibration = *selected;
    const NormalizedRect source{
        static_cast<float>(std::max<double>(rect->left, origin_x)),
        static_cast<float>(std::max<double>(rect->top, origin_y)),
        static_cast<float>(std::min<double>(rect->right, origin_x + region_width)),
        static_cast<float>(std::min<double>(rect->bottom, origin_y + region_height))};
    if (source.right <= source.left || source.bottom <= source.top) return false;
    double min_x = 1, min_y = 1, max_x = 0, max_y = 0;
    bool found = false;
    for (int edge = 0; edge < 4; ++edge) {
      for (int step = 0; step <= 8; ++step) {
        const double t = step / 8.0;
        const double x = edge < 2 ? source.left + t * (source.right - source.left) :
            edge == 2 ? source.left : source.right;
        const double y = edge >= 2 ? source.top + t * (source.bottom - source.top) :
            edge == 0 ? source.top : source.bottom;
        double rx = 0, ry = 0;
        if (!rtc_console::FisheyeRectifiedPoint(calibration.eyes[eye],
            (x - origin_x) / region_width * calibration.width - 0.5,
            (y - origin_y) / region_height * calibration.height - 0.5, &rx, &ry)) continue;
        const auto& crop = calibration.valid_crop;
        rx = ((rx + 0.5) / calibration.width - crop[0]) / (crop[2] - crop[0]);
        ry = ((ry + 0.5) / calibration.height - crop[1]) / (crop[3] - crop[1]);
        min_x = std::min(min_x, rx); max_x = std::max(max_x, rx);
        min_y = std::min(min_y, ry); max_y = std::max(max_y, ry);
        found = true;
      }
    }
    if (!found || max_x <= 0 || min_x >= 1 || max_y <= 0 || min_y >= 1) return false;
    *rect = {static_cast<float>(origin_x + std::clamp(min_x, 0.0, 1.0) * region_width),
             static_cast<float>(origin_y + std::clamp(min_y, 0.0, 1.0) * region_height),
             static_cast<float>(origin_x + std::clamp(max_x, 0.0, 1.0) * region_width),
             static_cast<float>(origin_y + std::clamp(max_y, 0.0, 1.0) * region_height)};
    return true;
#else
    return false;
#endif
  }

#if defined(_WIN32)
  void UpdateTextureFromFrame(const VideoFrameView& frame) {
#else
  void UpdateTextureFromFrame(const VideoFrameView& frame, bool render_lr_pixel_interleave,
                              int render_width_pixels, int render_height_pixels) {
#endif
    if (frame.buffer.empty() || frame.width == 0 || frame.height == 0 ||
        frame.dimension != 4 || frame.width > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        frame.height > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        frame.width > std::numeric_limits<size_t>::max() / frame.height / frame.dimension) {
      return;
    }

    const size_t expected_size = frame.width * frame.height * frame.dimension;
    if (frame.buffer.size() < expected_size) {
      return;
    }

    VideoTextureView& texture_view = video_textures_[frame.stream_key];
    if (texture_view.texture == 0) {
      glGenTextures(1, &texture_view.texture);
      texture_view.width = 0;
      texture_view.height = 0;
      texture_view.uploaded_frame_seq = 0;
#if !defined(_WIN32)
      texture_view.uploaded_with_lr_interleave = false;
#endif
    }

    const unsigned char* upload_data = frame.buffer.data();
    int upload_width = static_cast<int>(frame.width);
    int upload_height = static_cast<int>(frame.height);
#if defined(_WIN32)
    // ImGui executes draw commands later. Freeze each stream texture for this
    // entire UI frame, even if a newer decode arrives between panel/fullscreen.
    const int render_frame = ImGui::GetFrameCount();
    if (texture_view.uploaded_render_frame == render_frame) return;
    texture_view.uploaded_render_frame = render_frame;
    if (texture_view.uploaded_frame_seq == frame.frame_seq &&
        texture_view.width == upload_width && texture_view.height == upload_height) return;
#else
    bool uploaded_with_lr_interleave = false;
    if (render_lr_pixel_interleave && !UseFisheyeForFrame(frame) &&
        render_width_pixels > 0 && render_height_pixels > 0 &&
        RasterizeFrameToRenderedHorizontalInterleave(
            frame, static_cast<size_t>(render_width_pixels),
            static_cast<size_t>(render_height_pixels),
            &texture_view.remapped_buffer)) {
      upload_data = texture_view.remapped_buffer.data();
      uploaded_with_lr_interleave = true;
      upload_width = render_width_pixels;
      upload_height = render_height_pixels;
    }

    if (texture_view.uploaded_frame_seq == frame.frame_seq &&
        texture_view.uploaded_with_lr_interleave == uploaded_with_lr_interleave &&
        texture_view.width == upload_width && texture_view.height == upload_height) {
      return;
    }
#endif

    glBindTexture(GL_TEXTURE_2D, texture_view.texture);
#if defined(_WIN32)
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
#else
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    uploaded_with_lr_interleave ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                    uploaded_with_lr_interleave ? GL_NEAREST : GL_LINEAR);
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    if (texture_view.width != upload_width || texture_view.height != upload_height) {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, upload_width, upload_height, 0, GL_BGRA,
                   GL_UNSIGNED_INT_8_8_8_8, upload_data);
      texture_view.width = upload_width;
      texture_view.height = upload_height;
    } else {
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, upload_width, upload_height, GL_BGRA,
                      GL_UNSIGNED_INT_8_8_8_8, upload_data);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    texture_view.uploaded_frame_seq = frame.frame_seq;
#if !defined(_WIN32)
    texture_view.uploaded_with_lr_interleave = uploaded_with_lr_interleave;
#endif
  }

  void ReleaseVideoTextures() {
    for (auto& item : video_textures_) {
      if (item.second.texture != 0) {
        glDeleteTextures(1, &item.second.texture);
        item.second.texture = 0;
      }
    }
    video_textures_.clear();
    video_render_log_states_.clear();
  }

  float DrawNetStatsHint(const UiLayout& layout) {
    std::vector<NetStatsView> stats_snapshot;
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      for (const auto& it : net_stats_) {
        stats_snapshot.push_back(it.second);
      }
    }

    const ImGuiWindowFlags hint_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings;
    const float hint_width = std::max(1.0f, layout.control_size.x);
    const float hint_x = layout.control_pos.x;
    const float preferred_y = layout.control_pos.y;
    const float minimum_y = layout.viewport_pos.y + kPanelMargin;
    const float viewport_bottom =
        layout.viewport_pos.y + layout.viewport_size.y - kPanelMargin;
    const float hint_y = std::max(minimum_y, preferred_y);
    const float available_height = std::max(1.0f, viewport_bottom - hint_y);
    const float hint_height = std::min(available_height,
      std::max(1.0f, layout.control_size.y * 0.45f));
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::SetNextWindowPos(ImVec2(hint_x, hint_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(hint_width, hint_height),
                             ImGuiCond_Always);
    if (focus_netstats_hint_) {
      ImGui::SetNextWindowFocus();
      focus_netstats_hint_ = false;
    }
    ImGui::Begin("##NetStatsHint", nullptr, hint_flags);

    ui::Section("媒体流统计");
    double video_delay_ms = -1;
    for (const NetStatsView& stats : stats_snapshot) {
      if (stats.input && stats.delay.estimated_receive_ms >= 0) {
        video_delay_ms =
            std::max(video_delay_ms, stats.delay.estimated_receive_ms);
      }
    }
    if (video_delay_ms >= 0) {
      ImGui::Text("视频延迟：%.1f ms", video_delay_ms);
    } else {
      ImGui::TextDisabled("视频延迟：--");
    }
    if (stats_snapshot.empty()) {
      ui::EmptyState("暂无媒体流", "设备开始发送媒体后，将显示统计信息。");
      ImGui::End();
      return hint_y + hint_height;
    }

    if (ImGui::BeginTable("NetStatsHintTable", 9,
                          ImGuiTableFlags_SizingStretchProp |
                              ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_ScrollX |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(-FLT_MIN, ImGui::GetContentRegionAvail().y))) {
      ImGui::TableSetupColumn("视频源", ImGuiTableColumnFlags_WidthFixed, 150);
      ImGui::TableSetupColumn("对端", ImGuiTableColumnFlags_WidthFixed, 65);
      ImGui::TableSetupColumn("方向", ImGuiTableColumnFlags_WidthFixed, 45);
      ImGui::TableSetupColumn("码率", ImGuiTableColumnFlags_WidthFixed, 85);
      ImGui::TableSetupColumn("帧率", ImGuiTableColumnFlags_WidthFixed, 40);
      ImGui::TableSetupColumn("网络 ms", ImGuiTableColumnFlags_WidthFixed, 80);
      ImGui::TableSetupColumn("缓冲 ms", ImGuiTableColumnFlags_WidthFixed, 85);
      ImGui::TableSetupColumn("解码 ms", ImGuiTableColumnFlags_WidthFixed, 85);
      ImGui::TableSetupColumn("接收 ms", ImGuiTableColumnFlags_WidthFixed, 85);
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableHeadersRow();

      for (const NetStatsView& s : stats_snapshot) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted(s.source_id.c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", s.session_id);
        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(s.input ? "接收" : "发送");
        ImGui::TableSetColumnIndex(3);
        ImGui::Text("%lu", s.bitrate_bps);
        ImGui::TableSetColumnIndex(4);
        ImGui::Text("%u", s.fps);
        const double delays[] = {s.delay.network_ms, s.delay.jitter_buffer_ms,
                                 s.delay.decode_ms, s.delay.estimated_receive_ms};
        for (int index = 0; index < 4; ++index) {
          ImGui::TableSetColumnIndex(5 + index);
          if (delays[index] >= 0) {
            ImGui::Text("%.1f", delays[index]);
          } else {
            ImGui::TextDisabled("--");
          }
        }
      }
      ImGui::EndTable();
    }

    ImGui::End();
    return hint_y + hint_height;
  }

  void DrawEventLogHint(const UiLayout& layout, float requested_minimum_y) {
    const ImGuiWindowFlags hint_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings;
      const float hint_width = std::max(1.0f, layout.control_size.x);
      const float hint_height = std::max(1.0f,
        layout.viewport_pos.y + layout.viewport_size.y - kPanelMargin - requested_minimum_y);
      const float hint_x = layout.control_pos.x;
      const float preferred_y = requested_minimum_y;
    const float minimum_y = layout.viewport_pos.y + kPanelMargin;
    const float maximum_y = layout.viewport_pos.y + layout.viewport_size.y -
                            kPanelMargin - hint_height;
    const float hint_y =
        std::max(minimum_y, std::min(preferred_y, maximum_y));
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::SetNextWindowPos(ImVec2(hint_x, hint_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(hint_width, hint_height),
                             ImGuiCond_Always);
    if (focus_eventlog_hint_) {
      ImGui::SetNextWindowFocus();
      focus_eventlog_hint_ = false;
    }

    ImGui::Begin("##EventLogHint", nullptr, hint_flags);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("事件日志");
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - 160));
    ImGui::Checkbox("跟随最新", &auto_scroll_);
    ImGui::Separator();
    ImGui::BeginChild("EventLogEntries", ImVec2(0, 0), false);
    {
      std::lock_guard<std::mutex> lock(log_mutex_);
      if (logs_.empty()) {
        ui::EmptyState("暂无事件", "连接与设备事件将在此显示。");
      } else {
        const bool follow = auto_scroll_ && (ImGui::GetScrollY() >= ImGui::GetScrollMaxY());
        for (size_t i = 0; i < logs_.size(); ++i) {
          ImGui::PushStyleColor(ImGuiCol_Text, i % 2 == 0
              ? ImVec4(0.79f, 0.85f, 0.90f, 1) : ui::Muted());
          ImGui::TextWrapped("%s", logs_[i].c_str());
          ImGui::PopStyleColor();
          ImGui::Separator();
        }
        if (follow) ImGui::SetScrollHereY(1.0f);
      }
    }
    ImGui::EndChild();
    ImGui::End();
  }

  void AppendLog(const std::string& message) {
    std::lock_guard<std::mutex> lock(log_mutex_);
    std::cout << message << std::endl;
    if (options_.no_render) {
      return;
    }
    logs_.push_back(message);
    if (logs_.size() > 2000) {
      logs_.erase(logs_.begin(), logs_.begin() + 500);
    }
  }

  void AppendLogWithCode(const char* action, RtcErrorCode code) {
    std::ostringstream oss;
    oss << action << ": " << RtcErrorMessage(code) << " (" << static_cast<int>(code)
        << ")";
    AppendLog(oss.str());
  }

  void ApplyPendingUiActions() {
    if ((viewed_session_ != 0 && !IsBoundSession(viewed_session_)) ||
        (vehicle_takeover_active_ &&
         !IsBoundSession(vehicle_control_targets_.selected_target()))) {
      viewed_session_ = 0;
      ResetVehicleControlOnUi(false);
    }
    if (pending_reset_session_state_.exchange(false)) {
      ResetSessionStateOnUi();
    }
    if (pending_reset_vehicle_control_.exchange(false)) {
      ResetVehicleControlOnUi(false);
    }
  }

  void RequestSessionStateReset() { pending_reset_session_state_.store(true); }

  void RequestVehicleControlReset() {
    pending_reset_vehicle_control_.store(true);
  }

  void ResetSessionStateOnUi() {
    StopMediaFeed();
    remote_audio_player_.Clear();
    CloseFullscreenVideo();

    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      net_stats_.clear();
    }
    {
      std::lock_guard<std::mutex> lock(video_mutex_);
      remote_video_frames_by_source_.clear();
    }
    {
      std::lock_guard<std::mutex> lock(edge_feedback_mutex_);
      edge_feedback_by_session_.clear();
    }

    remote_video_frames_.store(0);
    remote_audio_frames_.store(0);
    local_audio_frames_.store(0);
    captured_audio_frames_.store(0);
    session_playback_ = remote_audio_player_.stats();
    remote_video_frame_seq_.store(0);
    ReleaseVideoTextures();
  }

  void ResetVehicleControlOnUi(bool clear_targets) {
    vehicle_takeover_active_ = false;
    if (clear_targets) {
      {
        std::lock_guard<std::mutex> lock(device_identity_mutex_);
        device_slots_.Clear();
      }
      viewed_session_ = 0;
      vehicle_control_targets_.Clear();
      video_view_state_.Clear();
    }
    vehicle_control_enabled_ = false;
    ClearVehicleInput();
    gamepad_dog_actions_.Reset();
    vehicle_event_acks_.Clear();
    has_last_vehicle_command_ = false;
  }

  void QueryRooms() {
    RtcRooms rooms = nullptr;
    size_t count = 0;
    const RtcErrorCode code = RtcQueryRooms(&rooms, &count);
    AppendLogWithCode("RtcQueryRooms", code);
    if (code != RtcErrorCode::OK) {
      return;
    }

    rooms_.clear();
    for (size_t i = 0; i < count; ++i) {
      rooms_.push_back(rooms[i].roomid ? rooms[i].roomid : "");
    }
    RtcDestoryRooms(rooms, count);

    if (!rooms_.empty()) {
      selected_room_ = 0;
    } else {
      selected_room_ = -1;
    }
  }

  void JoinSelectedRoom() {
    if (selected_room_ < 0 || selected_room_ >= static_cast<int>(rooms_.size())) {
      AppendLog("无法加入：尚未选择房间");
      return;
    }

    EnsureMediaSources();
    const RtcErrorCode code =
        RtcJoinRoom(const_cast<char*>(rooms_[selected_room_].c_str()));
    AppendLogWithCode("RtcJoinRoom", code);
  }

  void EnsureMediaSources() {
    if (!video_source_added_) {
      AddVideoSource();
    } else if (selected_video_source_ == 0) {
      StartVideoFeed();
    }
    EnsureAudioSource();
  }

  void EnsureAudioSource() {
    if (!audio_source_added_) {
      AddAudioSource();
    } else if (!audio_capture_.running()) {
      ApplyAudioInputSelection();
    }
  }

  void AddAudioSource() {
    const RtcErrorCode code =
        RtcAddExternalAudioSource(kExternalAudioSource, RtcPriorityType::High);
    AppendLogWithCode("RtcAddExternalAudioSource", code);
    if (code != RtcErrorCode::OK) {
      return;
    }

    audio_source_added_ = true;
    ApplyAudioInputSelection();
  }

  void ApplyAudioInputSelection() {
    audio_capture_.Stop();
    if (options_.no_render || !audio_source_added_ ||
        selected_audio_input_ < 0 ||
        selected_audio_input_ >=
            static_cast<int>(audio_input_choices_.size())) {
      return;
    }
    const AudioDeviceChoice& choice =
        audio_input_choices_[selected_audio_input_];
    if (!choice.enabled) {
      AppendLog("音频输入已禁用");
      return;
    }

    rtc_audio::AudioCaptureOptions capture_options;
    if (choice.device_id != rtc_audio::kSystemDefaultDeviceId) {
      capture_options.device_name = choice.label;
    }
    capture_options.sample_rate = 48000;
    capture_options.channels = 1;
    capture_options.frame_duration_ms = 10;
    std::string error_message;
    const bool started = audio_capture_.Start(
        capture_options,
        [this](const rtc_audio::AudioFrameView& frame) {
          captured_audio_frames_.fetch_add(1, std::memory_order_relaxed);
          if (mic_muted_.load()) return;
          RtcPCMData pcm;
          pcm.bits_per_sample = frame.bits_per_sample;
          pcm.sample_rate = frame.sample_rate;
          pcm.number_of_channels = frame.number_of_channels;
          pcm.number_of_frames = frame.number_of_frames;
          pcm.buffer = const_cast<void*>(frame.data);
          pcm.sz_buffer = frame.data_size;
          if (RtcSendAudioFrame(kExternalAudioSource, &pcm) ==
              RtcErrorCode::OK) {
            local_audio_frames_.fetch_add(1, std::memory_order_relaxed);
          }
        },
        &error_message);
    if (!started) {
      AppendLog("麦克风启动失败（" + choice.label + "）" + error_message);
      return;
    }
    AppendLog(std::string("音频输入已启动：") + choice.label);
  }

  // 设备重开和设备选择均在 UI 线程进行，音频接收线程只记录失败。
  void CheckAudioPlayback(std::chrono::steady_clock::time_point now) {
    if (!output_enabled_.load() || now < next_playback_check_) return;
    const auto failed = remote_audio_player_.stats().failed_pushes;
    if (failed != logged_playback_failures_) {
      AppendLog("音频播放入队失败，累计 " + std::to_string(failed) + " 帧");
      logged_playback_failures_ = failed;
    }
    next_playback_check_ = now + std::chrono::seconds(1);
    if (!remote_audio_player_.running() || playback_errors_.load() >= 3) {
      AppendLog("尝试重新打开音频输出设备");
      ApplyAudioOutputSelection();
    }
  }

  void ApplyAudioOutputSelection() {
    output_enabled_.store(false);
    playback_errors_.store(0);
    remote_audio_player_.Stop();
    if (options_.no_render || selected_audio_output_ < 0 ||
        selected_audio_output_ >=
            static_cast<int>(audio_output_choices_.size())) {
      return;
    }
    const AudioDeviceChoice& choice =
        audio_output_choices_[selected_audio_output_];
    if (!choice.enabled) {
      AppendLog("音频输出已禁用");
      return;
    }

    rtc_audio::AudioPlaybackOptions playback_options;
    if (choice.device_id != rtc_audio::kSystemDefaultDeviceId) {
      playback_options.device_name = choice.label;
    }
    std::string error_message;
    next_playback_check_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    const bool opened = remote_audio_player_.Start(playback_options, &error_message);
    output_enabled_.store(true);
    if (!opened) {
      AppendLog("音频输出启动失败 " + error_message);
      return;
    }
    AppendLog(std::string("Audio output selected: ") + choice.label);
  }

  void AddVideoSource() {
    if (selected_video_source_ == 0) {
      const RtcErrorCode code =
          RtcAddExternalVideoSource(kExternalVideoSource, RtcPriorityType::High);
      AppendLogWithCode("RtcAddExternalVideoSource", code);
      if (code == RtcErrorCode::OK) {
        video_source_added_ = true;
        if (yuv_frames_.empty()) {
          LoadYuvFrames();
        }
        StartVideoFeed();
      }
      return;
    }

    const size_t device_index = static_cast<size_t>(selected_video_source_ - 1);
    RtcVideoDeviceCapability capability;
    capability.width = 1280;
    capability.height = 720;
    capability.max_fps = 30;

    const RtcErrorCode code =
        RtcAddDeviceVideoSource(device_index, &capability, RtcPriorityType::High);
    AppendLogWithCode("RtcAddDeviceVideoSource", code);
    if (code == RtcErrorCode::OK) {
      video_source_added_ = true;
    }
  }

  void LoadYuvFrames() {
    std::ifstream file(yuv_path_, std::ios::binary);
    if (!file.good()) {
      AppendLog(std::string("Cannot open YUV file: ") + yuv_path_);
      return;
    }

    const size_t width = 1280;
    const size_t height = 720;
    const size_t frame_bytes = width * height * 3 / 2;
    const size_t max_frames = 300;

    while (yuv_frames_.size() < max_frames) {
      RtcYUV420pFrame frame;
      frame.width = width;
      frame.height = height;
      frame.stride_Y = width;
      frame.stride_U = width / 2;
      frame.stride_V = width / 2;
      frame.sz_buffer = frame_bytes;
      frame.buffer = new unsigned char[frame_bytes];
      file.read(reinterpret_cast<char*>(frame.buffer),
                static_cast<std::streamsize>(frame_bytes));
      if (file.gcount() != static_cast<std::streamsize>(frame_bytes)) {
        delete[] frame.buffer;
        break;
      }
      yuv_frames_.push_back(frame);
    }

    std::ostringstream oss;
    oss << "Loaded YUV frames: " << yuv_frames_.size();
    AppendLog(oss.str());
  }

  void StartVideoFeed() {
    if (video_thread_.joinable() || yuv_frames_.empty()) {
      return;
    }

    stop_media_feed_.store(false);
    video_thread_ = std::thread([this]() {
      size_t idx = 0;
      while (!stop_media_feed_.load()) {
        if (idx >= yuv_frames_.size()) {
          idx = 0;
        }
        RtcSendFrame(kExternalVideoSource, &yuv_frames_[idx]);
        ++idx;
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
      }
    });
  }

  void StopMediaFeed() {
    audio_capture_.Stop();
    stop_media_feed_.store(true);
    if (video_thread_.joinable()) {
      video_thread_.join();
    }
  }

  void FreeMediaBuffers() {
    for (RtcYUV420pFrame& frame : yuv_frames_) {
      delete[] frame.buffer;
      frame.buffer = nullptr;
    }
    yuv_frames_.clear();
  }

  static void OnRoom(RtcRoomOperation op, RtcRoomId roomid) {
    if (!instance_) {
      return;
    }
    std::ostringstream oss;
    oss << "Room event: op=" << static_cast<int>(op)
        << " room=" << (roomid ? roomid : "");
    instance_->AppendLog(oss.str());
  }

  static void OnP2PState(RtcSessionId sessionid, RtcP2PState state) {
    if (!instance_) {
      return;
    }
    std::ostringstream oss;
    oss << "P2P: session=" << sessionid << " state=" << P2PStateText(state);
    instance_->AppendLog(oss.str());

    if (state == RtcP2PState::P2PConnected) {
      instance_->vehicle_control_targets_.SetP2PConnected(sessionid, true);
      instance_->AppendLog(
          "设备已连接，请选择设备后再使用键盘控制");
    }
    if (state == RtcP2PState::P2PDisconnected || state == RtcP2PState::P2PClosed ||
        state == RtcP2PState::P2PFailed) {
      {
        std::lock_guard<std::mutex> lock(instance_->device_identity_mutex_);
        instance_->device_slots_.Disconnect(sessionid);
      }
      {
        std::lock_guard<std::mutex> lock(instance_->video_mutex_);
        for (auto frame = instance_->remote_video_frames_by_source_.begin();
             frame != instance_->remote_video_frames_by_source_.end();) {
          if (frame->second && frame->second->remote_sessionid == sessionid) {
            frame = instance_->remote_video_frames_by_source_.erase(frame);
          } else {
            ++frame;
          }
        }
      }
      {
        std::lock_guard<std::mutex> lock(instance_->edge_feedback_mutex_);
        instance_->edge_feedback_by_session_.erase(sessionid);
      }
      instance_->video_view_state_.Erase(sessionid);
      {
        std::lock_guard<std::mutex> lock(instance_->vision_detection_mutex_);
        instance_->fused_detections_.erase(sessionid);
      }
      if (instance_->vehicle_control_targets_.SetP2PConnected(sessionid,
                                                               false)) {
        instance_->RequestVehicleControlReset();
      }
    }
  }

  static void OnDataChannelState(RtcSessionId sessionid, RtcDataChannelLabel label,
                                 RtcDataChannelState state) {
    if (!instance_) {
      return;
    }
    std::ostringstream oss;
    oss << "DataChannel: session=" << sessionid << " label="
        << (label ? label : "") << " state=" << static_cast<int>(state);
    instance_->AppendLog(oss.str());

    if (label && std::strcmp(label, fused::kFusedDetectionChannel) == 0) {
      std::lock_guard<std::mutex> lock(instance_->vision_detection_mutex_);
      if (state == DataChannelOpen) {
        instance_->fused_detections_.try_emplace(sessionid);
      } else if (state == DataChannelClosed) {
        instance_->fused_detections_.erase(sessionid);
      }
    }
    if (label &&
        std::strcmp(label, vts_rtc::vehicle::kVehicleControlChannelLabel) == 0) {
      const bool open = state == RtcDataChannelState::DataChannelOpen;
      instance_->vehicle_control_targets_.SetControlChannelOpen(sessionid,
                                                                 open);
    }
  }

  static void OnServerConnectionState(RtcServerConnectionState state) {
    if (!instance_) {
      return;
    }
    instance_->server_state_.store(state);
    if (state != ServerLogined) {
      instance_->auto_room_opened_.store(false);
      {
        std::lock_guard<std::mutex> lock(instance_->vision_detection_mutex_);
        instance_->fused_detections_.clear();
      }
      {
        std::lock_guard<std::mutex> lock(instance_->device_identity_mutex_);
        instance_->device_slots_.Clear();
      }
      instance_->RequestVehicleControlReset();
      instance_->RequestSessionStateReset();
    }
    std::ostringstream oss;
    oss << "服务器状态：" << ServerStateText(state);
    instance_->AppendLog(oss.str());
  }

  static void OnRecvMessage(RtcSessionId remote_sessionid, RtcDataChannelLabel label,
                            const char* msg, size_t msg_size) {
    if (!instance_) {
      return;
    }
    if (label &&
        std::strcmp(label, rtc_runtime::kDeviceIdentityChannelLabel) == 0) {
      if (msg == nullptr || msg_size == 0 || msg_size > 64) {
        return;
      }
      const std::string device_id(msg, msg_size);
      if (!rtc_runtime::IsValidDeviceId(device_id)) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(instance_->device_identity_mutex_);
        instance_->device_slots_.Identify(remote_sessionid, device_id);
      }
      const auto selected = instance_->vehicle_control_targets_.selected_target();
      if (selected != 0 && !instance_->IsBoundSession(selected)) {
        instance_->RequestVehicleControlReset();
      }
      instance_->AppendLog("Device identity: " + device_id + " session=" +
                           std::to_string(remote_sessionid));
      return;
    }
    if (label &&
        std::strcmp(label, fused::kFusedDetectionChannel) == 0) {
      instance_->HandleFusedDetectionMessage(remote_sessionid, msg, msg_size);
      return;
    }
    if (label &&
        std::strcmp(label, vts_rtc::vehicle::kVehicleEventChannelLabel) == 0) {
      instance_->HandleVehicleEventMessage(remote_sessionid, msg, msg_size);
      return;
    }
    if (label &&
        std::strcmp(label, vts_rtc::vehicle::kVehicleStateChannelLabel) == 0) {
      instance_->HandleVehicleStateMessage(remote_sessionid, msg, msg_size);
      return;
    }

    std::ostringstream oss;
    oss << "Recv msg from " << remote_sessionid << " [" << (label ? label : "")
        << "] bytes=" << msg_size;
    if (msg && msg_size > 0) {
      const size_t preview = std::min<size_t>(msg_size, 128);
      oss << " preview='" << std::string(msg, msg + preview) << "'";
    }
    instance_->AppendLog(oss.str());
  }

  void HandleVehicleEventMessage(RtcSessionId remote_sessionid,
                                 const char* msg,
                                 size_t msg_size) {
    if (!msg || msg_size == 0) {
      AppendLog("Vehicle event decode failed: empty payload");
      return;
    }
    const vts_rtc::vehicle::DecodeResult decoded =
        vts_rtc::vehicle::DecodeEnvelope(
            reinterpret_cast<const uint8_t*>(msg), msg_size);
    if (!decoded ||
        decoded.envelope.type != vts_rtc::vehicle::MessageType::EventAck) {
      std::ostringstream oss;
      oss << "Vehicle event decode failed from " << remote_sessionid;
      if (!decoded) {
        oss << ": " << decoded.error_message;
      } else {
        oss << ": unexpected message type";
      }
      AppendLog(oss.str());
      return;
    }

    const vts_rtc::vehicle::EventAck& ack = decoded.envelope.event_ack;
    rtc_console::DogActionAckContext context;
    if (vehicle_event_acks_.ResolveDogAction(ack.request_id, &context)) {
      if (context.log_result || !ack.accepted) {
        std::ostringstream oss;
        oss << "Dog action result: action=" << DogActionText(context.action)
            << " request_id=" << ack.request_id
            << " accepted=" << (ack.accepted ? "true" : "false")
            << " error=" << VehicleErrorCodeText(ack.error_code);
        AppendLog(oss.str());
      }
      return;
    }

    std::ostringstream oss;
    oss << "Vehicle event ack from " << remote_sessionid
        << " request_id=" << ack.request_id
        << " accepted=" << (ack.accepted ? "true" : "false")
        << " error=" << VehicleErrorCodeText(ack.error_code);
    AppendLog(oss.str());
  }

  void HandleVehicleStateMessage(RtcSessionId remote_sessionid,
                                 const char* msg,
                                 size_t msg_size) {
    if (!msg || msg_size == 0) {
      std::ostringstream oss;
      oss << "Vehicle state decode failed from " << remote_sessionid
          << ": empty payload";
      AppendLog(oss.str());
      return;
    }

    const vts_rtc::vehicle::DecodeResult decoded =
        vts_rtc::vehicle::DecodeEnvelope(
            reinterpret_cast<const uint8_t*>(msg), msg_size);
    if (!decoded) {
      std::ostringstream oss;
      oss << "Vehicle state decode failed from " << remote_sessionid
          << " bytes=" << msg_size << ": " << decoded.error_message;
      AppendLog(oss.str());
      return;
    }
    if (decoded.envelope.type !=
        vts_rtc::vehicle::MessageType::VehicleState) {
      std::ostringstream oss;
      oss << "Vehicle state decode failed from " << remote_sessionid
          << " bytes=" << msg_size << ": unexpected message type="
          << static_cast<uint32_t>(decoded.envelope.type);
      AppendLog(oss.str());
      return;
    }

    const vts_rtc::vehicle::VehicleState& state =
        decoded.envelope.vehicle_state;
    const auto now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(edge_feedback_mutex_);
      EdgeFeedbackView& feedback =
          edge_feedback_by_session_[remote_sessionid];
      feedback.envelope_seq = decoded.envelope.seq;
      feedback.state = state;
      feedback.updated_at = now;
    }
    if (!vehicle_state_log_limiter_.ShouldLog(
            static_cast<uint64_t>(remote_sessionid),
            static_cast<uint32_t>(state.active_gear), state.watchdog_stopped,
            now)) {
      return;
    }

    std::ostringstream oss;
    oss << "Vehicle state from " << remote_sessionid << " ["
        << vts_rtc::vehicle::kVehicleStateChannelLabel << "] bytes="
        << msg_size << " seq=" << decoded.envelope.seq
        << " active_gear=" << VehicleGearText(state.active_gear)
        << " last_received_drive_seq=" << state.last_received_drive_seq
        << " watchdog_stopped="
        << (state.watchdog_stopped ? "true" : "false");
    AppendLog(oss.str());
  }

  void HandleFusedDetectionMessage(RtcSessionId remote_sessionid,
                                   const char* msg, size_t msg_size) {
    std::lock_guard<std::mutex> lock(vision_detection_mutex_);
    const auto entry = fused_detections_.find(remote_sessionid);
    if (entry != fused_detections_.end()) {
      entry->second.Update(msg, msg_size, std::chrono::steady_clock::now());
    }
  }

  static void OnRecvAudioFrame(RtcSessionId,
                               RtcAudioSourceId,
                               RtcMediaSourceType,
                               size_t bits_per_sample,
                               size_t sample_rate,
                               size_t number_of_channels,
                               size_t number_of_frames,
                               const void* audio_data,
                               size_t sz_audio_data) {
    if (!instance_) {
      return;
    }
    instance_->remote_audio_frames_.fetch_add(1);
    if (instance_->output_enabled_.load()) {
      rtc_audio::AudioFrameView frame;
      frame.bits_per_sample = bits_per_sample;
      frame.sample_rate = sample_rate;
      frame.number_of_channels = number_of_channels;
      frame.number_of_frames = number_of_frames;
      frame.data = audio_data;
      frame.data_size = sz_audio_data;
      if (instance_->remote_audio_player_.PushFrame(frame)) {
        instance_->playback_errors_.store(0);
        RtcPCMData pcm;
        pcm.bits_per_sample = bits_per_sample;
        pcm.sample_rate = sample_rate;
        pcm.number_of_channels = number_of_channels;
        pcm.number_of_frames = number_of_frames;
        pcm.buffer = const_cast<void*>(audio_data);
        pcm.sz_buffer = sz_audio_data;
        RtcProcessAudioRenderFrame(
            &pcm, instance_->remote_audio_player_.queued_duration_ms());
      } else {
        instance_->playback_errors_.fetch_add(1);
      }
    }
  }

  static void OnRecvFrame(RtcSessionId remote_sessionid,
                          RtcVideoSourceId sourceid,
                          RtcMediaSourceType source_type,
                          size_t width,
                          size_t height,
                          size_t dimension,
                          const unsigned char* buffer,
                          size_t sz_buffer) {
    if (!instance_) {
      return;
    }

    instance_->remote_video_frames_.fetch_add(1);
    // The SDK callback buffer is borrowed. Keep one owned copy only when a
    // renderer needs it; never retain the callback pointer after returning.
    if (instance_->options_.no_render) return;
    if (!sourceid || !buffer || width == 0 || height == 0 || sz_buffer == 0) {
      return;
    }
    if (dimension != 4 || width > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        width > std::numeric_limits<size_t>::max() / height / dimension) return;
    const size_t expected_bytes = width * height * dimension;
    if (sz_buffer < expected_bytes) return;
    auto view = std::make_shared<VideoFrameView>();
    view->stream_key = MakeVideoStreamKey(remote_sessionid, sourceid);
    view->source_id = sourceid;
    view->remote_sessionid = remote_sessionid;
    view->source_type = source_type;
    view->width = width;
    view->height = height;
    view->dimension = dimension;
    view->frame_seq = instance_->remote_video_frame_seq_.fetch_add(1) + 1;
    view->buffer.assign(buffer, buffer + expected_bytes);

    {
      std::lock_guard<std::mutex> lock(instance_->video_mutex_);
      instance_->remote_video_frames_by_source_[view->stream_key] = view;
    }
  }

#if defined(DOZER_RTC_HAS_VIDEO_DELAY_STATS)
  static void OnVideoDelayStats(RtcSessionId session_id, RtcVideoSourceId source,
                               const RtcVideoDelayStatsV1* delay) {
    if (!instance_ || !source || !delay ||
        delay->struct_size != sizeof(RtcVideoDelayStatsV1)) {
      return;
    }
    const std::string key = std::to_string(session_id) + "|" + source + "|in";
    std::lock_guard<std::mutex> lock(instance_->stats_mutex_);
    auto found = instance_->net_stats_.find(key);
    if (found != instance_->net_stats_.end()) {
      found->second.delay.network_ms = delay->network_ms;
      found->second.delay.jitter_buffer_ms = delay->jitter_buffer_ms;
      found->second.delay.decode_ms = delay->decode_ms;
      found->second.delay.estimated_receive_ms = delay->estimated_receive_ms;
    }
  }
#endif

  static void OnChannelNetworkStats(RtcSessionId session_id, RtcNetStats stats) {
    if (!instance_) {
      return;
    }

    NetStatsView view;
    view.session_id = session_id;
    view.input = stats.input;
    if (stats.video_stats.sourceid) {
      view.source_id = stats.video_stats.sourceid;
    }
    view.bitrate_bps = stats.video_stats.bitrate_bps;
    view.width = stats.video_stats.width;
    view.height = stats.video_stats.height;
    view.fps = stats.video_stats.fps;
    view.loss_rate = stats.video_stats.loss_rate;
    view.delay_ms = stats.video_stats.delay_ms;
    view.key_frame_count = stats.video_stats.key_frame_count;
    view.fir_count = stats.video_stats.fir_count;
    view.pli_count = stats.video_stats.pli_count;
    view.nack_count = stats.video_stats.nack_count;
    if (stats.video_stats.codec_name) {
      view.codec_name = stats.video_stats.codec_name;
    }

    if (view.source_id.empty() && stats.audio_stats.sourceid) {
      view.source_id = stats.audio_stats.sourceid;
      view.bitrate_bps = stats.audio_stats.bitrate_bps;
      view.codec_name = "audio";
    }

    if (!view.source_id.empty()) {
      const std::string source_key =
          std::to_string(session_id) + "|" + view.source_id +
          (view.input ? "|in" : "|out");
      std::lock_guard<std::mutex> lock(instance_->stats_mutex_);
      instance_->net_stats_[source_key] = view;
    }
  }

 private:
  static RtcConsoleApp* instance_;

  rtc_console::AppOptions options_;
  bool auto_open_room_ = false;
  std::atomic<RtcServerConnectionState> server_state_{ServerDisconnected};
  std::atomic<bool> auto_room_opened_{false};
  std::chrono::steady_clock::time_point last_auto_open_attempt_{};
  std::atomic<uint64_t> remote_video_frames_{0};
  std::atomic<uint64_t> remote_audio_frames_{0};
  std::atomic<uint64_t> local_audio_frames_{0};
  std::atomic<uint64_t> remote_video_frame_seq_{0};
  std::atomic<bool> pending_reset_session_state_{false};
  std::atomic<bool> pending_reset_vehicle_control_{false};
  rtc_console::VehicleControlTargetRegistry vehicle_control_targets_;
  rtc_audio::AudioCapture audio_capture_;
  rtc_audio::AudioPlayback remote_audio_player_;
  std::atomic<bool> mic_muted_{false};
  std::atomic<bool> output_enabled_{false};
  std::atomic<uint64_t> captured_audio_frames_{0};
  std::atomic<uint64_t> playback_errors_{0};
  uint64_t logged_playback_failures_ = 0;
  rtc_audio::AudioPlaybackStats session_playback_;
  std::chrono::steady_clock::time_point next_playback_check_{};
  SDLOpenGLWindow* ui_window_ = nullptr;

  std::mutex log_mutex_;
  std::vector<std::string> logs_;
  rtc_console::VehicleStateLogLimiter vehicle_state_log_limiter_;
  bool auto_scroll_ = true;
  int active_page_ = 0;
  rtc_console::AppConfig saved_settings_;
  rtc_console::AppConfig settings_draft_;
  std::string settings_status_;
  int settings_category_ = 0;
  int connections_tab_ = 0;
  bool show_video_status_ = false;
  bool focus_netstats_hint_ = false;
  bool focus_eventlog_hint_ = false;
  bool vehicle_control_enabled_ = false;
  bool vehicle_takeover_active_ = false;
  bool video_debug_enabled_ = false;
  RtcSessionId viewed_session_ = 0;
  std::map<std::string, std::vector<ImGuiKey>> key_bindings_;
  bool vehicle_keyboard_active_ = false;
  bool vehicle_gamepad_active_ = false;
  float vehicle_throttle_ = 0.5f;
  double steering_wheel_range_deg_ = 900.0;
  double steering_wheel_angle_deg_ = 0.0;
  rtc_console::VehicleControlInput vehicle_keyboard_input_;
  rtc_console::VehicleControlInput vehicle_gamepad_input_;
  rtc_console::VehicleControlInput vehicle_input_;
  SDL_Gamepad* gamepad_ = nullptr;
  uint64_t last_gamepad_throttle_change_ms_ = 0;
  rtc_console::GamepadDogActionState gamepad_dog_actions_;
  rtc_console::VehicleEventAckTracker vehicle_event_acks_;
  uint64_t vehicle_control_seq_ = 1;
  uint64_t vehicle_event_request_id_ = 1;
  uint64_t video_view_control_seq_ = 1;
  uint64_t last_vehicle_control_sent_ms_ = 0;
  uint64_t last_vehicle_send_error_log_ms_ = 0;
  bool has_last_vehicle_command_ = false;
  vts_rtc::vehicle::DriveCommand last_vehicle_command_;

  std::mutex stats_mutex_;
  std::map<std::string, NetStatsView> net_stats_;

  std::mutex video_mutex_;
  std::map<std::string, std::shared_ptr<VideoFrameView>> remote_video_frames_by_source_;
  std::map<std::string, VideoTextureView> video_textures_;
  std::map<std::string, std::string> video_render_log_states_;
  std::ofstream video_render_log_file_{"rtc_console_video_render.log",
                                       std::ios::app};
  bool video_render_log_error_reported_ = false;
  std::mutex vision_detection_mutex_;
  std::map<RtcSessionId, rtc_console::FusedDetectionView> fused_detections_;
  std::mutex edge_feedback_mutex_;
  std::map<uint32_t, EdgeFeedbackView> edge_feedback_by_session_;
  bool render_lr_pixel_interleave_ = false;
#if defined(_WIN32)
  std::unique_ptr<rtc_console::StereoFisheyeCalibration> fisheye_calibration_;
  std::map<std::string, std::unique_ptr<rtc_console::StereoFisheyeCalibration>>
      surround_fisheye_calibrations_;
  rtc_console::StereoFisheyeRenderer fisheye_renderer_;
  bool render_fisheye_ = false;
  bool render_surround_fisheye_ = false;
  uint64_t fisheye_hint_until_ms_ = 0;
#endif
  std::map<RtcSessionId, uint64_t> video_view_frame_thresholds_;
  rtc_console::VideoViewState video_view_state_;
  rtc_console::VideoFullscreenState fullscreen_video_;
  uint64_t fullscreen_last_activity_ms_ = 0;
  int fullscreen_open_frame_ = -1;
  bool focus_fullscreen_video_ = false;
  bool fullscreen_video_window_forced_ = false;
  bool fullscreen_video_window_was_fullscreen_ = false;

  bool rtc_inited_ = false;
  bool video_source_added_ = false;
  bool audio_source_added_ = false;

  std::vector<std::string> video_sources_ = {"本地 YUV420p"};
  int selected_video_source_ = 0;
  std::vector<AudioDeviceChoice> audio_input_choices_;
  std::vector<AudioDeviceChoice> audio_output_choices_;
  int selected_audio_input_ = 1;
  int selected_audio_output_ = 1;

  std::vector<std::string> rooms_;
  int selected_room_ = -1;

  char open_room_id_[128];

  std::string rtc_cfg_path_;
  std::string yuv_path_;

  std::atomic<bool> stop_media_feed_{false};
  std::thread video_thread_;

  std::vector<RtcYUV420pFrame> yuv_frames_;
};

RtcConsoleApp* RtcConsoleApp::instance_ = nullptr;

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
  SetConsoleOutputCP(CP_UTF8);
#endif
  try {
    const rtc_console::AppOptions options =
        rtc_console::ParseOptions(argc, argv);
    if (options.show_help) {
      rtc_console::PrintUsage(argv[0]);
      return 0;
    }

    SDL_SetMainReady();
    RtcConsoleApp app(options);
    if (!app.Init()) {
      return 1;
    }
    app.Run();
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "rtc_console: " << ex.what() << std::endl;
    rtc_console::PrintUsage(argv[0]);
    return 1;
  }
}
