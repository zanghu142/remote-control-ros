#include "edge_application.h"

#include "video_send_planner.h"
#include "rtc_camera/single/frame_converter.h"
#include <libyuv.h>
#include <array>

#include "rtc_audio/audio_device.h"
#include "dozer_rtc_edge/ros_audio_source.h"
#include "rtc_edge/camera_video_sources.h"
#include "rtc_edge/single_camera_streaming_module.h"
#include "rtc_logging/rtc_logging.h"
#include "rtc_runtime/process_runtime.h"
#include "rtc_runtime/rtc_session.h"
#include "rtc_runtime/device_identity.h"
#include "rtc_vehicle/vehicle_control_interface.h"
#include "rtc_vehicle_protocol/vehicle_control_protocol.h"
#include "dozer_rtc_edge/ros_context.h"
#include "dozer_msgs/msg/fused_detection_array.hpp"
#include "fused_detection.pb.h"
#include "fused_detection_channel.h"
#include "rtc_vision/view_control_protocol.h"
#include "rtc_dog/dog_command_forwarder.h"

#include <stdint.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace rtc_edge_app {
namespace {

using rtc_runtime::RtcSession;
namespace fused = dozer::perception::v1;

class FusedDetectionPublisher {
 public:
  void Start() {
    const auto context = rtc_edge::AcquireRosContext();
    node_ = std::make_shared<rclcpp::Node>(
        "rtc_fused_detection", rclcpp::NodeOptions().context(context));
    subscription_ = node_->create_subscription<dozer_msgs::msg::FusedDetectionArray>(
        "/perception/fused_detections", rclcpp::SensorDataQoS().keep_last(32),
        [this](dozer_msgs::msg::FusedDetectionArray::ConstSharedPtr message) {
          const auto source = message->source_id;
          latest_by_source_[source] = std::move(message);
        });
    rclcpp::ExecutorOptions options;
    options.context = context;
    executor_ = std::make_unique<rclcpp::executors::SingleThreadedExecutor>(options);
    executor_->add_node(node_);
  }

  void ChannelState(RtcSessionId peer, RtcDataChannelState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state == DataChannelOpen) {
      peers_.insert(peer);
    } else if (state == DataChannelClosed) {
      peers_.erase(peer);
    }
  }

  void ClearPeers() {
    std::lock_guard<std::mutex> lock(mutex_);
    peers_.clear();
  }

  void Tick(bool ready) {
    executor_->spin_all(std::chrono::milliseconds(2));
    decltype(latest_by_source_) latest;
    latest.swap(latest_by_source_);
    if (latest.empty() || !ready) return;
    std::unordered_set<RtcSessionId> peers;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      peers = peers_;
    }
    if (peers.empty()) return;

    for (const auto& entry : latest) {
      Send(*entry.second, peers);
    }
  }

 private:
  void Send(const dozer_msgs::msg::FusedDetectionArray& message,
            const std::unordered_set<RtcSessionId>& peers) {
    fused::FusedSnapshot snapshot;
    snapshot.set_sequence(++sequence_);
    snapshot.set_capture_time_ns(static_cast<int64_t>(message.header.stamp.sec) *
                                1000000000LL + message.header.stamp.nanosec);
    snapshot.set_frame_id(message.header.frame_id);
    snapshot.set_source_id(message.source_id);
    snapshot.set_frame_seq(message.frame_seq);
    snapshot.set_image_width(message.image_width);
    snapshot.set_image_height(message.image_height);
    for (const auto& detection : message.detections) {
      auto* target = snapshot.add_targets();
      target->set_class_id(detection.class_id);
      target->set_score(detection.score);
      target->set_x(detection.x);
      target->set_y(detection.y);
      target->set_width(detection.w);
      target->set_height(detection.h);
      target->set_has_track_id(detection.has_track_id);
      target->set_track_id(detection.track_id);
      target->set_has_3d(detection.has_3d);
      target->set_camera_source_id(detection.camera_source_id);
      target->set_radar_source_id(detection.radar_source_id);
      target->set_radar_sensor_id(detection.radar_sensor_id);
      target->set_radar_object_id(detection.radar_object_id);
      target->set_position_x(detection.position_x);
      target->set_position_y(detection.position_y);
      target->set_position_z(detection.position_z);
      target->set_velocity_x(detection.velocity_x);
      target->set_velocity_y(detection.velocity_y);
      target->set_velocity_z(detection.velocity_z);
      target->set_radar_rcs(detection.radar_rcs);
    }
    std::string payload;
    if (snapshot.ByteSizeLong() > fused::kMaxFusedSnapshotBytes ||
        !snapshot.SerializeToString(&payload)) {
      RCLCPP_WARN_THROTTLE(node_->get_logger(), *node_->get_clock(), 2000,
                           "Dropping oversized or unencodable fused snapshot");
      return;
    }
    for (const auto peer : peers) {
      if (RtcSendData(peer, fused::kFusedDetectionChannel, payload.data(),
                      payload.size()) != RtcErrorCode::OK) {
        RCLCPP_WARN_THROTTLE(node_->get_logger(), *node_->get_clock(), 2000,
                             "Failed to send fused snapshot over RTC");
      }
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::Subscription<dozer_msgs::msg::FusedDetectionArray>::SharedPtr subscription_;
  std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> executor_;
  std::map<std::string, dozer_msgs::msg::FusedDetectionArray::ConstSharedPtr> latest_by_source_;
  std::mutex mutex_;
  std::unordered_set<RtcSessionId> peers_;
  uint64_t sequence_ = 0;
};

constexpr uint64_t kInactiveVideoViewSendIntervalMs = 1000;
constexpr uint64_t kMaxMainLoopSleepMs = 10;
constexpr const char* kEdgeAudioSourceId = "edge_audio";

rtc_edge::SingleCameraStreamingModuleOptions MakeSurroundCameraOptions(
    const std::string& device,
    const char* video_source_id,
    std::function<bool(RtcSession*, const rtc_camera::single::ConvertedCameraFrame&)> handler) {
  rtc_edge::SingleCameraStreamingModuleOptions options;
  options.capture.device = device;
  options.video_source_id = video_source_id;
  options.frame_handler = std::move(handler);
  return options;
}

class EdgeCameraModules {
 public:
  explicit EdgeCameraModules(const EdgeOptions& options)
      : front_enabled_(!options.surround_camera.front_device.empty()),
        rear_enabled_(!options.surround_camera.rear_device.empty()),
        left_enabled_(!options.surround_camera.left_device.empty()),
        right_enabled_(!options.surround_camera.right_device.empty()),
        video_send_planner_(std::chrono::milliseconds(
            kInactiveVideoViewSendIntervalMs)),
        stereo_camera_(options.camera),
        front_camera_(MakeSurroundCameraOptions(
            options.surround_camera.front_device,
            rtc_edge::kSurroundFrontVideoSourceId,
            [this](RtcSession* session, const rtc_camera::single::ConvertedCameraFrame& frame) { return SubmitSurround(session, frame, 0); })),
        rear_camera_(MakeSurroundCameraOptions(
            options.surround_camera.rear_device,
            rtc_edge::kSurroundRearVideoSourceId,
            [this](RtcSession* session, const rtc_camera::single::ConvertedCameraFrame& frame) { return SubmitSurround(session, frame, 1); })),
        left_camera_(MakeSurroundCameraOptions(
            options.surround_camera.left_device,
            rtc_edge::kSurroundLeftVideoSourceId,
            [this](RtcSession* session, const rtc_camera::single::ConvertedCameraFrame& frame) { return SubmitSurround(session, frame, 2); })),
        right_camera_(MakeSurroundCameraOptions(
            options.surround_camera.right_device,
            rtc_edge::kSurroundRightVideoSourceId,
            [this](RtcSession* session, const rtc_camera::single::ConvertedCameraFrame& frame) { return SubmitSurround(session, frame, 3); })) {
    grid_frame_.assign(640 * 360 * 3 / 2, 128);
    std::fill(grid_frame_.begin(), grid_frame_.begin() + 640 * 360, 16);
  }

  ~EdgeCameraModules() {
    Stop();
  }

  bool Start(RtcSession* rtc_session, std::string* error_message) {
    if (started_) {
      return true;
    }
    if (rtc_session == nullptr) {
      if (error_message != nullptr) {
        *error_message = "RTC session must not be null";
      }
      return false;
    }

    std::string module_error;
    if (!stereo_camera_.Start(&module_error)) {
      SetStartError("stereo camera", module_error, error_message);
      Stop();
      return false;
    }
    if (front_enabled_ && !front_camera_.Start(&module_error)) {
      SetStartError("surround front camera", module_error, error_message);
      Stop();
      return false;
    }
    if (rear_enabled_ && !rear_camera_.Start(&module_error)) {
      SetStartError("surround rear camera", module_error, error_message);
      Stop();
      return false;
    }
    if (left_enabled_ && !left_camera_.Start(&module_error)) {
      SetStartError("surround left camera", module_error, error_message);
      Stop();
      return false;
    }
    if (right_enabled_ && !right_camera_.Start(&module_error)) {
      SetStartError("surround right camera", module_error, error_message);
      Stop();
      return false;
    }

    {
      std::lock_guard<std::mutex> lock(video_view_mutex_);
      video_send_planner_.Reset();
      send_plan_dirty_ = true;
      next_send_plan_update_ = std::chrono::steady_clock::time_point();
    }
    {
      std::lock_guard<std::mutex> lock(worker_mutex_);
      rtc_session_ = rtc_session;
      stop_requested_ = false;
      worker_error_.clear();
      ResetWorkerState(&stereo_worker_);
      ResetWorkerState(&front_worker_);
      ResetWorkerState(&rear_worker_);
      ResetWorkerState(&left_worker_);
      ResetWorkerState(&right_worker_);
    }

    try {
      stereo_worker_.thread = std::thread([this] {
        RunCameraWorker(&stereo_worker_, &stereo_camera_);
      });
      if (front_enabled_) {
        front_worker_.thread = std::thread([this] {
          RunCameraWorker(&front_worker_, &front_camera_);
        });
      }
      if (rear_enabled_) {
        rear_worker_.thread = std::thread([this] {
          RunCameraWorker(&rear_worker_, &rear_camera_);
        });
      }
      if (left_enabled_) {
        left_worker_.thread = std::thread([this] {
          RunCameraWorker(&left_worker_, &left_camera_);
        });
      }
      if (right_enabled_) {
        right_worker_.thread = std::thread([this] {
          RunCameraWorker(&right_worker_, &right_camera_);
        });
      }
    } catch (const std::exception& ex) {
      SetStartError("camera streaming worker", ex.what(), error_message);
      Stop();
      return false;
    }

    RefreshVideoSendPlan(std::chrono::steady_clock::now(), true);
    started_ = true;
    return true;
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(worker_mutex_);
      stop_requested_ = true;
    }
    worker_condition_.notify_all();

    if (right_enabled_) {
      right_camera_.RequestStop();
    }
    if (left_enabled_) {
      left_camera_.RequestStop();
    }
    if (rear_enabled_) {
      rear_camera_.RequestStop();
    }
    if (front_enabled_) {
      front_camera_.RequestStop();
    }
    stereo_camera_.RequestStop();

    JoinWorker(&right_worker_);
    JoinWorker(&left_worker_);
    JoinWorker(&rear_worker_);
    JoinWorker(&front_worker_);
    JoinWorker(&stereo_worker_);

    stereo_camera_.Stop();
    if (right_enabled_) {
      right_camera_.Stop();
    }
    if (left_enabled_) {
      left_camera_.Stop();
    }
    if (rear_enabled_) {
      rear_camera_.Stop();
    }
    if (front_enabled_) {
      front_camera_.Stop();
    }
    rtc_session_ = nullptr;
    started_ = false;
  }

  bool Tick(std::string* error_message) {
    {
      std::lock_guard<std::mutex> lock(worker_mutex_);
      if (!worker_error_.empty()) {
        if (error_message != nullptr) {
          *error_message = worker_error_;
        }
        return false;
      }
      if (stop_requested_) {
        return true;
      }
    }
    RefreshVideoSendPlan(std::chrono::steady_clock::now(), false);
    return true;
  }

  void SetEnabledView(vts_rtc::vision::ViewMode enabled_view,
                      RtcSessionId sessionid = 0, uint64_t seq = 0) {
    if (enabled_view < vts_rtc::vision::ViewMode::Binocular ||
      enabled_view > vts_rtc::vision::ViewMode::SurroundRight) {
      return;
    }
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(video_view_mutex_);
      if (sessionid != 0) {
        const auto previous = view_sequences_.find(sessionid);
        if (previous != view_sequences_.end() && seq <= previous->second) return;
        view_sequences_[sessionid] = seq;
      }
      if (enabled_view_ != enabled_view) {
        enabled_view_ = enabled_view;
        grid_updated_.fill(false);
        send_plan_dirty_ = true;
        changed = true;
      }
    }
    if (changed) {
      RefreshVideoSendPlan(std::chrono::steady_clock::now(), true);
    }
  }

  void ResetViewSession(RtcSessionId sessionid) {
    {
      std::lock_guard<std::mutex> lock(video_view_mutex_);
      view_sequences_.erase(sessionid);
    }
    SetEnabledView(vts_rtc::vision::ViewMode::Binocular);
  }

 private:
  bool SubmitSurround(RtcSession* session,
                      const rtc_camera::single::ConvertedCameraFrame& frame,
                      size_t index) {
    std::unique_lock<std::mutex> lock(video_view_mutex_);
    using vts_rtc::vision::ViewMode;
    const bool grid = enabled_view_ == ViewMode::Binocular || enabled_view_ == ViewMode::Surround;
    if (!grid && static_cast<uint32_t>(enabled_view_) != index + 3) {
      return true;
    }
    const int width = grid ? 640 : 1280;
    const int height = grid ? 360 : 720;
    std::vector<uint8_t> send_frame;
    if (!grid) send_frame.resize(width * height * 3 / 2);
    uint8_t* output = grid ? grid_frame_.data() : send_frame.data();
    const int offset_x = grid ? static_cast<int>(index % 2) * 320 : 0;
    const int offset_y = grid ? static_cast<int>(index / 2) * 180 : 0;
    if (libyuv::I420Scale(frame.data, frame.stride_y,
                         frame.data + frame.stride_y * frame.height, frame.stride_u,
                         frame.data + frame.stride_y * frame.height + frame.stride_u * (frame.height / 2), frame.stride_v,
                         frame.width, frame.height,
                         output + offset_y * width + offset_x, width,
                         output + width * height + (offset_y / 2) * (width / 2) + offset_x / 2, width / 2,
                         output + width * height * 5 / 4 + (offset_y / 2) * (width / 2) + offset_x / 2, width / 2,
                         grid ? 320 : width, grid ? 180 : height, libyuv::kFilterBox) != 0) {
      return false;
    }
    if (grid) {
      grid_updated_[index] = true;
      const bool ready = (!front_enabled_ || grid_updated_[0]) &&
                         (!rear_enabled_ || grid_updated_[1]) &&
                         (!left_enabled_ || grid_updated_[2]) &&
                         (!right_enabled_ || grid_updated_[3]);
      if (!ready) return true;
      send_frame = grid_frame_;
      grid_updated_.fill(false);
    }
    // RTC 同步发送时，断线回调可能正等待同一把锁。发送缓冲区由本次调用独占。
    lock.unlock();
    const char* sources[] = {rtc_edge::kSurroundFrontVideoSourceId, rtc_edge::kSurroundRearVideoSourceId,
                             rtc_edge::kSurroundLeftVideoSourceId, rtc_edge::kSurroundRightVideoSourceId};
    return session->SendI420Frame(grid ? "surround_grid" : sources[index], send_frame.data(),
                                 send_frame.size(), width, height, width, width / 2, width / 2);
  }

  struct CameraWorkerState {
    bool continuous = false;
    bool pending_send = false;
    std::thread thread;
  };

  static void ResetWorkerState(CameraWorkerState* worker) {
    if (worker == nullptr) {
      return;
    }
    worker->continuous = false;
    worker->pending_send = false;
  }

  static bool UpdateWorkerPlan(const CameraSendPlan& plan,
                               CameraWorkerState* worker) {
    if (worker == nullptr) {
      return false;
    }
    bool changed = worker->continuous != plan.continuous;
    worker->continuous = plan.continuous;
    if (worker->continuous) {
      if (worker->pending_send) {
        worker->pending_send = false;
        changed = true;
      }
    } else if (plan.send_once && !worker->pending_send) {
      worker->pending_send = true;
      changed = true;
    }
    return changed;
  }

  void RefreshVideoSendPlan(std::chrono::steady_clock::time_point now,
                            bool force) {
    VideoSendPlan send_plan;
    {
      std::lock_guard<std::mutex> lock(video_view_mutex_);
      if (!force && !send_plan_dirty_ && now < next_send_plan_update_) {
        return;
      }
      send_plan = video_send_planner_.Next(enabled_view_, now);
      if (send_plan.grid.continuous) {
        send_plan.front.continuous = send_plan.rear.continuous = true;
        send_plan.left.continuous = send_plan.right.continuous = true;
      }
      send_plan_dirty_ = false;
      next_send_plan_update_ =
          now + std::chrono::milliseconds(kInactiveVideoViewSendIntervalMs);
    }

    bool notify_workers = false;
    {
      std::lock_guard<std::mutex> lock(worker_mutex_);
      if (stop_requested_) {
        return;
      }
      notify_workers |= UpdateWorkerPlan(send_plan.stereo, &stereo_worker_);
      if (front_enabled_) {
        notify_workers |= UpdateWorkerPlan(send_plan.front, &front_worker_);
      }
      if (rear_enabled_) {
        notify_workers |= UpdateWorkerPlan(send_plan.rear, &rear_worker_);
      }
      if (left_enabled_) {
        notify_workers |= UpdateWorkerPlan(send_plan.left, &left_worker_);
      }
      if (right_enabled_) {
        notify_workers |= UpdateWorkerPlan(send_plan.right, &right_worker_);
      }
    }
    if (notify_workers) {
      worker_condition_.notify_all();
    }
  }

  bool WaitForWorker(CameraWorkerState* worker, bool* continuous) {
    std::unique_lock<std::mutex> lock(worker_mutex_);
    worker_condition_.wait(lock, [this, worker] {
      return stop_requested_ || worker->continuous || worker->pending_send;
    });
    if (stop_requested_) {
      return false;
    }
    if (continuous != nullptr) {
      *continuous = worker->continuous;
    }
    worker->pending_send = false;
    return true;
  }

  template <typename Module>
  void RunCameraWorker(CameraWorkerState* worker, Module* module) {
    bool continuous = false;
    while (WaitForWorker(worker, &continuous)) {
      std::string module_error;
      if (!module->Tick(rtc_session_, true, continuous, &module_error)) {
        ReportWorkerError(module_error);
        return;
      }
    }
  }

  void ReportWorkerError(const std::string& error_message) {
    {
      std::lock_guard<std::mutex> lock(worker_mutex_);
      if (worker_error_.empty()) {
        worker_error_ = error_message.empty()
                            ? "Camera streaming worker failed"
                            : error_message;
      }
      stop_requested_ = true;
    }
    worker_condition_.notify_all();
  }

  static void JoinWorker(CameraWorkerState* worker) {
    if (worker != nullptr && worker->thread.joinable()) {
      worker->thread.join();
    }
  }

  void SetStartError(const char* module_name,
                     const std::string& module_error,
                     std::string* error_message) {
    if (error_message != nullptr) {
      *error_message = std::string(module_name) + " failed to start: " +
                       module_error;
    }
  }

  bool front_enabled_ = false;
  bool rear_enabled_ = false;
  bool left_enabled_ = false;
  bool right_enabled_ = false;
  VideoSendPlanner video_send_planner_;
  rtc_edge::DualCameraStreamingModule stereo_camera_;
  rtc_edge::SingleCameraStreamingModule front_camera_;
  rtc_edge::SingleCameraStreamingModule rear_camera_;
  rtc_edge::SingleCameraStreamingModule left_camera_;
  rtc_edge::SingleCameraStreamingModule right_camera_;
  RtcSession* rtc_session_ = nullptr;
  bool started_ = false;
  std::mutex worker_mutex_;
  std::condition_variable worker_condition_;
  bool stop_requested_ = true;
  std::string worker_error_;
  CameraWorkerState stereo_worker_;
  CameraWorkerState front_worker_;
  CameraWorkerState rear_worker_;
  CameraWorkerState left_worker_;
  CameraWorkerState right_worker_;
  std::mutex video_view_mutex_;
  std::map<RtcSessionId, uint64_t> view_sequences_;
  std::vector<uint8_t> grid_frame_;
  std::array<bool, 4> grid_updated_{{false, false, false, false}};
  vts_rtc::vision::ViewMode enabled_view_ =
      vts_rtc::vision::ViewMode::Binocular;
  bool send_plan_dirty_ = true;
  std::chrono::steady_clock::time_point next_send_plan_update_;
};

class EdgeAudioModule {
 public:
  explicit EdgeAudioModule(const AudioOptions& options) : options_(options) {}

  ~EdgeAudioModule() { Stop(); }

  bool Start(RtcSession* rtc_session, std::string* error_message) {
    Stop();
    if (rtc_session == nullptr) {
      if (error_message != nullptr) {
        *error_message = "RTC session must not be null";
      }
      return false;
    }
    rtc_session_ = rtc_session;

    if (options_.output_enabled) {
      rtc_audio::AudioPlaybackOptions playback_options;
      playback_options.device_name = options_.output_device;
      if (!playback_.Start(playback_options, error_message)) {
        Stop();
        return false;
      }
      rtc_logging::LogInfo(std::string("Audio output started: ") +
                           options_.output_device);
    }

    if (options_.input_enabled) {
      try {
        input_ = std::make_unique<rtc_edge::RosAudioSource>(
          options_.input_topic,
          [this](const rtc_audio::AudioFrameView& frame) {
            if (rtc_session_ != nullptr) {
              rtc_session_->SendAudioFrame(
                  frame.data, frame.data_size, frame.bits_per_sample,
                  frame.sample_rate, frame.number_of_channels,
                  frame.number_of_frames);
            }
          });
      } catch (const std::exception& error) {
        if (error_message != nullptr) { *error_message = error.what(); }
        Stop();
        return false;
      }
      rtc_logging::LogInfo(std::string("ROS audio input subscribed: ") +
                           options_.input_topic);
    }
    return true;
  }

  void Stop() {
    input_.reset();
    playback_.Stop();
    rtc_session_ = nullptr;
  }

  void PushRemoteFrame(size_t bits_per_sample,
                       size_t sample_rate,
                       size_t number_of_channels,
                       size_t number_of_frames,
                       const void* audio_data,
                       size_t audio_data_size) {
    if (!options_.output_enabled) {
      return;
    }
    rtc_audio::AudioFrameView frame;
    frame.bits_per_sample = bits_per_sample;
    frame.sample_rate = sample_rate;
    frame.number_of_channels = number_of_channels;
    frame.number_of_frames = number_of_frames;
    frame.data = audio_data;
    frame.data_size = audio_data_size;
    const bool accepted = playback_.PushFrame(frame);
    const auto stats = playback_.stats();
    if (!accepted || stats.dropped_old_frames || stats.hard_clears) {
      std::lock_guard<std::mutex> lock(playback_log_mutex_);
      const auto now = std::chrono::steady_clock::now();
      if (now >= next_playback_log_ &&
          (stats.failed_pushes != logged_.failed_pushes ||
           stats.dropped_old_frames != logged_.dropped_old_frames ||
           stats.hard_clears != logged_.hard_clears)) {
        next_playback_log_ = now + std::chrono::seconds(1);
        logged_ = stats;
        rtc_logging::LogInfo("Audio playback dropped_old=" +
            std::to_string(stats.dropped_old_frames) + " hard_clears=" +
            std::to_string(stats.hard_clears) + " failed=" +
            std::to_string(stats.failed_pushes));
      }
    }
    if (accepted) {
      RtcPCMData pcm;
      pcm.bits_per_sample = bits_per_sample;
      pcm.sample_rate = sample_rate;
      pcm.number_of_channels = number_of_channels;
      pcm.number_of_frames = number_of_frames;
      pcm.buffer = const_cast<void*>(audio_data);
      pcm.sz_buffer = audio_data_size;
      RtcProcessAudioRenderFrame(&pcm, playback_.queued_duration_ms());
    }
  }

 private:
  AudioOptions options_;
  RtcSession* rtc_session_ = nullptr;
  std::unique_ptr<rtc_edge::RosAudioSource> input_;
  rtc_audio::AudioPlayback playback_;
  std::mutex playback_log_mutex_;
  std::chrono::steady_clock::time_point next_playback_log_{};
  rtc_audio::AudioPlaybackStats logged_;
};

RtcSession::DataChannelConfig MakeDataChannel(
    const char* label,
    RtcPriorityType priority,
    bool ordered,
    int max_retransmits) {
  RtcSession::DataChannelConfig channel;
  channel.label = label;
  channel.priority = priority;
  channel.ordered = ordered;
  channel.max_retransmits = max_retransmits;
  return channel;
}

RtcSession::ExternalVideoSourceConfig MakeVideoSource(
    const char* source_id) {
  RtcSession::ExternalVideoSourceConfig source;
  source.source_id = source_id;
  source.priority = RtcPriorityType::High;
  return source;
}

RtcSession::Features MakeVehicleRtcFeatures(
    const SurroundCameraOptions& surround,
  const AudioOptions& audio) {
  RtcSession::Features features;
  features.enable_data_channel = false;
  features.enable_external_audio_source = audio.input_enabled;
  features.external_audio_source_id = kEdgeAudioSourceId;
  features.enable_external_video_source = true;
  features.external_video_source_id = rtc_edge::kStereoCameraVideoSourceId;
  features.room_action = RtcSession::RoomAction::Join;
  features.additional_data_channels.push_back(MakeDataChannel(
      rtc_runtime::kDeviceIdentityChannelLabel, RtcPriorityType::Medium,
      true, -1));
  features.additional_data_channels.push_back(MakeDataChannel(
      vts_rtc::vehicle::kVehicleControlChannelLabel, RtcPriorityType::High,
      false, 0));
  features.additional_data_channels.push_back(MakeDataChannel(
      vts_rtc::vehicle::kVehicleEventChannelLabel, RtcPriorityType::High,
      true, -1));
  features.additional_data_channels.push_back(MakeDataChannel(
      vts_rtc::vehicle::kVehicleStateChannelLabel, RtcPriorityType::Medium,
      false, 0));
  features.additional_data_channels.push_back(MakeDataChannel(
      vts_rtc::vision::kVideoViewControlChannelLabel, RtcPriorityType::High,
      true, -1));
  features.additional_data_channels.push_back(MakeDataChannel(
      fused::kFusedDetectionChannel, RtcPriorityType::Medium, false, 0));
  if (!surround.front_device.empty() || !surround.rear_device.empty() ||
      !surround.left_device.empty() || !surround.right_device.empty()) {
    features.additional_external_video_sources.push_back(MakeVideoSource("surround_grid"));
  }
  if (!surround.front_device.empty()) {
    features.additional_external_video_sources.push_back(
        MakeVideoSource(rtc_edge::kSurroundFrontVideoSourceId));
  }
  if (!surround.rear_device.empty()) {
    features.additional_external_video_sources.push_back(
        MakeVideoSource(rtc_edge::kSurroundRearVideoSourceId));
  }
  if (!surround.left_device.empty()) {
    features.additional_external_video_sources.push_back(
        MakeVideoSource(rtc_edge::kSurroundLeftVideoSourceId));
  }
  if (!surround.right_device.empty()) {
    features.additional_external_video_sources.push_back(
        MakeVideoSource(rtc_edge::kSurroundRightVideoSourceId));
  }
  return features;
}

uint64_t GetSteadyTimeMs() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

bool SendControlData(RtcSessionId remote_sessionid,
                     const char* label,
                     const std::vector<uint8_t>& payload) {
  if (label == nullptr || payload.empty()) {
    return false;
  }
  return RtcSendData(remote_sessionid, label,
                     reinterpret_cast<const char*>(payload.data()),
                     payload.size()) == RtcErrorCode::OK;
}

void WriteInfoLog(const std::string& message) {
  rtc_logging::LogInfo(message);
}

void WriteErrorLog(const std::string& message) {
  rtc_logging::LogError(message);
}

void HandleReceivedMessage(
    rtc_vehicle::VehicleControlModule* control_module,
    EdgeCameraModules* camera_modules,
    RtcSessionId remote_sessionid,
    RtcDataChannelLabel label,
    const char* message,
    size_t message_size) {
  if (label != nullptr &&
      std::string(label) == vts_rtc::vision::kVideoViewControlChannelLabel) {
    if (camera_modules == nullptr) {
      return;
    }
    const vts_rtc::vision::ViewControlDecodeResult decoded =
        vts_rtc::vision::DecodeViewControl(
            reinterpret_cast<const uint8_t*>(message), message_size);
    if (!decoded) {
      rtc_logging::LogError(std::string("Video view control decode failed: ") +
                            decoded.error_message);
      return;
    }
    camera_modules->SetEnabledView(decoded.envelope.command.enable_view,
                     remote_sessionid, decoded.envelope.seq);
    rtc_logging::LogInfo(
        std::string("Video view enabled: ") +
        vts_rtc::vision::ViewModeText(decoded.envelope.command.enable_view));
    return;
  }
  if (control_module == nullptr) {
    return;
  }
  control_module->EnqueueMessage(remote_sessionid, label, message,
                                 message_size);
}

void HandleP2PState(rtc_vehicle::VehicleControlModule* control_module,
                    RtcSessionId remote_sessionid,
                    RtcP2PState state) {
  if (control_module == nullptr) {
    return;
  }
  control_module->EnqueueP2PState(remote_sessionid, state);
}

void HandleDataChannelState(
    rtc_vehicle::VehicleControlModule* control_module,
    RtcSessionId remote_sessionid,
    RtcDataChannelLabel label,
    RtcDataChannelState state) {
  if (control_module == nullptr || label == nullptr ||
      state != DataChannelClosed) {
    return;
  }

  const std::string channel(label);
  const bool is_control_channel =
      channel == vts_rtc::vehicle::kVehicleControlChannelLabel;
  const bool is_event_channel =
      channel == vts_rtc::vehicle::kVehicleEventChannelLabel;
  if (is_control_channel || is_event_channel) {
    control_module->EnqueueP2PState(remote_sessionid, P2PClosed);
  }
}

void HandleServerConnectionState(
    rtc_vehicle::VehicleControlModule* control_module,
    RtcServerConnectionState state) {
  if (control_module != nullptr && state != ServerLogined) {
    control_module->EnqueueTransportDisconnected();
  }
}

RtcSession::Callbacks MakeVehicleRtcCallbacks(
    rtc_vehicle::VehicleControlModule* control_module,
    EdgeCameraModules* camera_modules,
    EdgeAudioModule* audio_module) {
  RtcSession::Callbacks callbacks;

  // RTC 回调需要记住控制模块指针，这里的 lambda 只负责转发参数。
  callbacks.recv_message =
      [control_module, camera_modules](RtcSessionId remote_sessionid,
                                       RtcDataChannelLabel label,
                                       const char* message,
                                       size_t message_size) {
        HandleReceivedMessage(control_module, camera_modules, remote_sessionid,
                              label, message, message_size);
      };
  callbacks.p2p_state =
      [control_module](RtcSessionId remote_sessionid, RtcP2PState state) {
        HandleP2PState(control_module, remote_sessionid, state);
      };
  callbacks.datachannel_state =
      [control_module, camera_modules](RtcSessionId remote_sessionid,
                       RtcDataChannelLabel label,
                       RtcDataChannelState state) {
        if (camera_modules && label && state == DataChannelClosed &&
            std::string(label) == vts_rtc::vision::kVideoViewControlChannelLabel) {
          camera_modules->ResetViewSession(remote_sessionid);
        }
        HandleDataChannelState(control_module, remote_sessionid, label, state);
      };
  callbacks.server_connection_state =
      [control_module](RtcServerConnectionState state) {
        HandleServerConnectionState(control_module, state);
      };
  callbacks.recv_audio_frame =
      [audio_module](RtcSessionId,
                     RtcAudioSourceId,
                     RtcMediaSourceType,
                     size_t bits_per_sample,
                     size_t sample_rate,
                     size_t number_of_channels,
                     size_t number_of_frames,
                     const void* audio_data,
                     size_t audio_data_size) {
        if (audio_module != nullptr) {
          audio_module->PushRemoteFrame(
              bits_per_sample, sample_rate, number_of_channels,
              number_of_frames, audio_data, audio_data_size);
        }
      };
  return callbacks;
}

void ShutdownApplication(
    rtc_vehicle::VehicleControlModule& control_module,
    RtcSession& rtc_session,
    EdgeCameraModules& camera_modules,
    EdgeAudioModule& audio_module) {
  control_module.Shutdown();
  audio_module.Stop();
  camera_modules.Stop();
  rtc_session.Shutdown();
}

void RunMainLoop(const EdgeOptions& options,
                 rtc_vehicle::VehicleControlModule& control_module,
                 RtcSession& rtc_session,
                 EdgeCameraModules& camera_modules,
                 FusedDetectionPublisher& fused_publisher) {
  const uint64_t main_loop_sleep_ms =
      std::max<uint64_t>(
          1, std::min<uint64_t>(kMaxMainLoopSleepMs,
                                options.control.state_interval_ms));
  while (!rtc_runtime::StopRequested()) {
    rtc_session.Tick();
    control_module.Tick(GetSteadyTimeMs());
    fused_publisher.Tick(rtc_session.IsReadyToSend());

    std::string camera_error;
    if (!camera_modules.Tick(&camera_error)) {
      throw std::runtime_error(camera_error);
    }

    if (options.frame_limit > 0) {
      const uint64_t frame_limit =
          static_cast<uint64_t>(options.frame_limit);
      if (rtc_session.sent_frames() >= frame_limit) {
        rtc_logging::LogInfo("Video frame send limit reached");
        rtc_runtime::RequestStop();
      }
    }
    std::this_thread::sleep_for(
        std::chrono::milliseconds(main_loop_sleep_ms));
  }
}

}  // 匿名命名空间

int RunEdgeApplication(const EdgeOptions& options) {
  // 根据配置选择 VehicleControlInterface 实现：
  //   - 启用狗控制 → DogCommandForwarder（DriveCommand → rosbridge → 狗）
  //   - 否则       → PlaceholderVehicleControlInterface（仅日志）
  std::unique_ptr<rtc_dog::DogCommandForwarder> dog_forwarder;
  std::unique_ptr<rtc_vehicle::PlaceholderVehicleControlInterface>
      placeholder_control;
  rtc_vehicle::VehicleControlInterface* vehicle_interface = nullptr;
  std::unique_ptr<rtc_vehicle::DebugVehicleControlInterface> debug_control;

  rtc_vehicle::VehicleControlModuleOptions control_options = options.control;
  if (options.vehicle_debug_mode) {
    debug_control = std::make_unique<rtc_vehicle::DebugVehicleControlInterface>(&WriteInfoLog);
    vehicle_interface = debug_control.get();
  } else if (options.dog_control.enabled) {
    rtc_dog::DogCommandForwarder::Config dog_config;
    dog_config.rosbridge_url = options.dog_control.rosbridge_url;
    dog_config.reconnect_interval_ms =
        options.dog_control.reconnect_interval_ms;
    dog_config.max_forward_speed = options.dog_control.max_forward_speed;
    dog_config.max_angular_speed = options.dog_control.max_angular_speed;
    dog_forwarder =
        std::make_unique<rtc_dog::DogCommandForwarder>(dog_config);
    vehicle_interface = dog_forwarder.get();
    // 狗模式：可恢复故障保持停车，连接恢复后仅接受更大的新序号。
    control_options.allow_watchdog_recovery = true;
    control_options.allow_interface_recovery = true;
  } else {
    placeholder_control =
        std::make_unique<rtc_vehicle::PlaceholderVehicleControlInterface>(
            &WriteInfoLog);
    vehicle_interface = placeholder_control.get();
  }

  rtc_vehicle::VehicleControlModule control_module(
      vehicle_interface, &SendControlData, &WriteInfoLog, &WriteErrorLog,
      control_options);

  EdgeCameraModules camera_modules(options);
  EdgeAudioModule audio_module(options.audio);
  FusedDetectionPublisher fused_publisher;
  RtcSession::Callbacks callbacks =
      MakeVehicleRtcCallbacks(&control_module, &camera_modules, &audio_module);
  const auto datachannel_state = callbacks.datachannel_state;
  const auto p2p_state = callbacks.p2p_state;
  callbacks.p2p_state = [p2p_state, &fused_publisher](RtcSessionId peer, RtcP2PState state) {
    p2p_state(peer, state);
    if (state == P2PDisconnected || state == P2PFailed || state == P2PClosed) {
      fused_publisher.ChannelState(peer, DataChannelClosed);
    }
  };
  const auto server_state = callbacks.server_connection_state;
  callbacks.server_connection_state = [server_state, &fused_publisher](RtcServerConnectionState state) {
    server_state(state);
    if (state != ServerLogined) fused_publisher.ClearPeers();
  };
  callbacks.datachannel_state =
      [datachannel_state, &options, &fused_publisher](RtcSessionId remote_sessionid,
                                   RtcDataChannelLabel label,
                                   RtcDataChannelState state) {
        datachannel_state(remote_sessionid, label, state);
        if (label && std::strcmp(label, fused::kFusedDetectionChannel) == 0) {
          fused_publisher.ChannelState(remote_sessionid, state);
        }
        if (state == DataChannelOpen && label != nullptr &&
            std::string(label) == rtc_runtime::kDeviceIdentityChannelLabel &&
            !options.device_id.empty()) {
          const auto result = RtcSendData(
              remote_sessionid, rtc_runtime::kDeviceIdentityChannelLabel,
              options.device_id.data(), options.device_id.size());
          if (result != RtcErrorCode::OK) {
            rtc_logging::LogError("Failed to send device identity");
          }
        }
      };
  RtcSession rtc_session(
      options.rtc,
      MakeVehicleRtcFeatures(options.surround_camera, options.audio),
      callbacks);

  try {
    fused_publisher.Start();
    std::string control_error;
    if (!control_module.Start(&control_error)) {
      throw std::runtime_error(std::string("Vehicle control module failed to start: ") +
                               control_error);
    }
    if (!rtc_session.Init()) {
      throw std::runtime_error("RTC session initialization failed");
    }

    std::string audio_error;
    if (!audio_module.Start(&rtc_session, &audio_error)) {
      throw std::runtime_error(std::string("Audio module failed to start: ") +
                               audio_error);
    }

    std::string camera_error;
    if (!camera_modules.Start(&rtc_session, &camera_error)) {
      throw std::runtime_error(std::string("Camera modules failed to start: ") +
                               camera_error);
    }

    RunMainLoop(options, control_module, rtc_session, camera_modules, fused_publisher);
  } catch (...) {
    // 运行中任意步骤失败时，都按相同顺序关闭已启动的模块。
    ShutdownApplication(control_module, rtc_session, camera_modules,
                        audio_module);
    throw;
  }

  ShutdownApplication(control_module, rtc_session, camera_modules,
                      audio_module);
  return 0;
}

}  // 命名空间 rtc_edge_app
