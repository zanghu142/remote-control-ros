#!/usr/bin/env bash
set -euo pipefail

workspace="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# 按 ROS_DISTRO 或 /opt/ros 下实际安装的发行版选择环境脚本，不再写死 Humble。
resolve_ros_setup() {
  if [[ -n "${ROS_DISTRO:-}" && -f "/opt/ros/${ROS_DISTRO}/setup.bash" ]]; then
    printf '/opt/ros/%s/setup.bash' "$ROS_DISTRO"
    return 0
  fi
  if [[ -f /opt/ros/humble/setup.bash ]]; then
    printf '/opt/ros/humble/setup.bash'
    return 0
  fi
  local candidate
  for candidate in /opt/ros/*/setup.bash; do
    if [[ -f "$candidate" ]]; then
      printf '%s' "$candidate"
      return 0
    fi
  done
  return 1
}

build=true
dry_run=false
viewer=false
edge_only=false
existing=keep
policy_argument=''
perception_cameras=front_left,front_right,front,rear,left,right
perception_argument=false
# auto：按平台自动判定（有 CUDA → tensorrt，否则有 RKNN 模型 → rknn）
perception_backend=auto
# 空表示按平台自动选择：RK3588 用 config-rk3588/rtc.cfg（相机映射不同）
rtc_config=''
# 相机/平台组合：auto（默认，自动识别）| jetson-gmsl | rk3588-gmsl | rk3588-ahd
# （也可用环境变量 DOZER_CAMERA_PROFILE 或 --camera-profile 指定）
camera_profile=''

# 运行期平台判定：与构建期 DOZER_TARGET_PLATFORM 对应，按硬件能力区分。
# 相机设备映射随平台不同（Jetson GMSL 用 /dev/video0-5，RK3588 的 CIF 节点不同），
# 因此 RTC 配置也要跟随平台选择，否则会在错误设备上打开失败。
detect_platform() {
  if [[ -d /usr/local/cuda ]]; then
    printf 'jetson'
    return 0
  fi
  if [[ -f "$workspace/src/perception/dozer_perception/model/yolo11n_int8.rknn" ]]; then
    printf 'rk3588'
    return 0
  fi
  printf 'generic'
}
radar_names=front_left,front_right,rear

usage() {
  if [[ "$edge_only" == true ]]; then
    printf '%s\n' \
      'Usage: ./start_edge.sh [--keep|--restart] [--no-build] [--dry-run]' \
      'Start RTC edge with direct cameras and audio only.'
  else
    printf '%s\n' \
      'Usage: ./start_all.sh [--keep|--restart] [--no-build] [--viewer|--headless] [--edge-only] [--dry-run]' \
      'Start direct-camera RTC edge, on-demand ROS images, perception, radar, audio, fusion and static TF.' \
      '  --viewer    Open the camera detection and front-left radar windows.' \
      '  --headless  Disable the preview windows (default).' \
      '  --edge-only Start only direct-camera RTC edge and audio.' \
      '  --perception-cameras NAMES  Comma-separated YOLO cameras (default: all six).' \
      '                             Choices: front_left,front_right,front,rear,left,right.' \
      '  --perception-backend NAME   Perception backend: auto|tensorrt|rknn.' \
      '                             auto: CUDA present -> tensorrt, else RKNN model -> rknn.' \
      '                             tensorrt = Jetson TensorRT, rknn = RK3588 NPU.' \
      '  --rtc-config PATH           RTC config file. Default: platform-specific' \
      '                             (RK3588 uses config-rk3588/rtc.cfg).' \
      '  --camera-profile NAME       Camera/platform profile: auto|jetson-gmsl|rk3588-gmsl|rk3588-ahd.' \
      '                             Default auto: detects from hardware (max9296 -> GMSL, jaguar1 -> AHD).' \
      '  --radar-names NAMES         Comma-separated radars (default: front_left,front_right,rear).'
  fi
  printf '%s\n' \
    '  --no-build  Use the existing workspace installation.' \
    '  --dry-run   Print commands without building or accessing hardware.' \
    '  --keep     Keep running modules and start missing modules (default).' \
    '  --restart  Stop existing requested modules before starting them again.' \
    '  -h, --help  Show this help.'
}

argument_error() {
  printf '%s\n' "$1" >&2
  usage >&2
  exit 2
}

while (( $# > 0 )); do
  case "$1" in
    --no-build) build=false ;;
    --headless) viewer=false ;;
    --viewer) viewer=true ;;
    --edge-only) edge_only=true ;;
    --dry-run) dry_run=true ;;
    --perception-cameras)
      (( $# >= 2 )) || argument_error '--perception-cameras requires a camera list.'
      perception_cameras="$2"
      perception_argument=true
      shift
      ;;
    --perception-backend)
      (( $# >= 2 )) || argument_error '--perception-backend requires tensorrt, rknn or auto.'
      perception_backend="$2"
      shift
      ;;
    --rtc-config)
      (( $# >= 2 )) || argument_error '--rtc-config requires a config file path.'
      rtc_config="$2"
      shift
      ;;
    --camera-profile)
      (( $# >= 2 )) || argument_error '--camera-profile requires a value: auto|jetson-gmsl|rk3588-gmsl|rk3588-ahd.'
      camera_profile="$2"
      shift
      ;;
    --radar-names)
      (( $# >= 2 )) || argument_error '--radar-names requires a radar list.'
      radar_names="$2"
      shift
      ;;
    --restart|--keep)
      [[ -z "$policy_argument" || "$policy_argument" == "$1" ]] || argument_error '--keep and --restart cannot be used together.'
      existing="${1#--}"
      policy_argument="$1"
      ;;
    -h|--help) usage; exit 0 ;;
    *) argument_error "Unknown argument: $1" ;;
  esac
  shift
done

if [[ "$edge_only" == true && "$perception_argument" == true ]]; then
  argument_error '--perception-cameras cannot be used with --edge-only.'
fi
if [[ "$edge_only" == true && "$viewer" == true ]]; then
  argument_error '--viewer cannot be used with --edge-only.'
fi
[[ -n "$radar_names" && "$radar_names" != *, ]] || argument_error 'Invalid radar list.'
IFS=, read -r -a selected_radar_names <<< "$radar_names"
declare -A selected_radars=()
for radar_name in "${selected_radar_names[@]}"; do
  case "$radar_name" in
    front_left|front_right|rear) ;;
    *) argument_error "Unknown radar: $radar_name" ;;
  esac
  [[ -z "${selected_radars[$radar_name]:-}" ]] || argument_error "Duplicate radar: $radar_name"
  selected_radars["$radar_name"]=true
done
[[ -n "$perception_cameras" && "$perception_cameras" != *, ]] || argument_error 'Invalid perception camera list.'
IFS=, read -r -a selected_perception_cameras <<< "$perception_cameras"
declare -A selected_camera_names=()
for camera_name in "${selected_perception_cameras[@]}"; do
  case "$camera_name" in
    front_left|front_right|front|rear|left|right) ;;
    *) argument_error "Unknown perception camera: $camera_name" ;;
  esac
  [[ -z "${selected_camera_names[$camera_name]:-}" ]] || argument_error "Duplicate perception camera: $camera_name"
  selected_camera_names["$camera_name"]=true
done

# 按平台 + 相机类型（GMSL/AHD）自动选择 RTC 配置：三套系统的相机设备映射不同，用错配置会打开失败。
runtime_platform="$(detect_platform)"

# RK3588 有两种相机板型：GMSL（max9296 解串器）和 AHD（jaguar1 桥接芯片）。
# 看 v4l-subdev 的 name：含 max9296 是 GMSL 板；含 jaguar1 是 AHD 板。
detect_rk3588_camera_type() {
  local names
  names="$(cat /sys/class/video4linux/v4l-subdev*/name 2>/dev/null || true)"
  if [[ "$names" == *max9296* ]]; then
    printf 'gmsl'
  elif [[ "$names" == *jaguar1* ]]; then
    printf 'ahd'
  elif [[ -e /dev/video22 && -e /dev/video23 ]]; then
    printf 'gmsl'
  else
    printf 'ahd'
  fi
}

if [[ -z "$camera_profile" ]]; then
  camera_profile="${DOZER_CAMERA_PROFILE:-auto}"
fi
if [[ "$camera_profile" == "auto" ]]; then
  case "$runtime_platform" in
    jetson) camera_profile='jetson-gmsl' ;;
    rk3588) camera_profile="rk3588-$(detect_rk3588_camera_type)" ;;
    *) camera_profile='generic' ;;
  esac
  printf 'Camera profile: %s (auto)\n' "$camera_profile"
else
  printf 'Camera profile: %s (explicit)\n' "$camera_profile"
fi
case "$camera_profile" in
  jetson-gmsl|rk3588-gmsl|rk3588-ahd|generic) ;;
  *) argument_error "Unknown camera profile: $camera_profile (expect auto|jetson-gmsl|rk3588-gmsl|rk3588-ahd)" ;;
esac

if [[ -z "$rtc_config" ]]; then
  case "$camera_profile" in
    rk3588-gmsl)
      [[ -f "$workspace/config-rk3588/rtc.cfg" ]] && rtc_config="$workspace/config-rk3588/rtc.cfg" ;;
    rk3588-ahd)
      [[ -f "$workspace/config-rk3588/rtc-ahd.cfg" ]] && rtc_config="$workspace/config-rk3588/rtc-ahd.cfg" ;;
  esac
fi
if [[ -n "$rtc_config" ]]; then
  printf 'Platform: %s, RTC config: %s\n' "$runtime_platform" "$rtc_config"
fi

# 感知相机名单默认跟随所选 RTC 配置里“有设备”的相机（--perception-cameras 显式给出则不动）。
# 例：rk3588-gmsl 的 edge.cfg 只配 front_left/front_right 两路，默认六路会在
# dozer.launch.py 报 "Shared-memory perception requires a direct device for front"。
if [[ "$perception_argument" == false && -n "$rtc_config" ]]; then
  perception_cameras="$(python3 - "$rtc_config" <<'PY'
import json, os, sys
p = sys.argv[1]
e = json.load(open(p)).get('edge', {})
if 'config' in e:
    q = e['config']
    if not os.path.isabs(q):
        q = os.path.join(os.path.dirname(p), q)
    e = json.load(open(q))
names = ['front_left', 'front_right', 'front', 'rear', 'left', 'right']
dev = {'front_left': e.get('stereo_camera', {}).get('left_device', ''),
       'front_right': e.get('stereo_camera', {}).get('right_device', '')}
for n in names[2:]:
    dev[n] = e.get('surround_camera', {}).get(n + '_device', '')
print(','.join(n for n in names if str(dev.get(n, '')).strip()))
PY
)"
  printf 'Perception cameras: %s (from edge config)\n' "$perception_cameras"
  # 重新计算上面按旧值建的校验数组 / 关联数组
  unset selected_perception_cameras
  IFS=, read -r -a selected_perception_cameras <<< "$perception_cameras"
  selected_camera_names=()
  for camera_name in "${selected_perception_cameras[@]}"; do
    selected_camera_names["$camera_name"]=true
  done
fi

# 车端固定使用 ROS_DOMAIN_ID=42（见 README），避免与开发机/其它机器人串流。
# 已有的环境变量优先，便于临时切域调试。
export ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-42}"
printf 'ROS_DOMAIN_ID=%s\n' "$ROS_DOMAIN_ID"

modules=(camera camera_topics radar audio perception fusion tf rtc viewer)
if [[ "$edge_only" == true ]]; then
  modules=(camera audio rtc)
  viewer=false
fi
declare -A running=()
declare -A running_perception=()
running_perception_mode=''

find_running_modules() {
  running=()
  running_perception=()
  running_perception_mode=''
  local process process_id module argument parent_id field value remainder camera_name camera_names_arg
  local -a command_args parent_args batch_camera_names
  for process in /proc/[0-9]*; do
    [[ -O "$process" && -r "$process/cmdline" ]] || continue
    command_args=()
    mapfile -d '' -t command_args < "$process/cmdline" 2>/dev/null || continue
    module=''
    for argument in "${command_args[@]:0:2}"; do
      case "$argument" in
        "$workspace/install/dozer_camera_gmsl/lib/dozer_camera_gmsl/camera_gmsl_node") module=camera ;;
        "$workspace/install/dozer_perception/lib/dozer_perception/camera_image_publisher.py") module=camera_topics ;;
        "$workspace/install/dozer_radar_sr73f/lib/dozer_radar_sr73f/radar_sr73f_node") module=radar ;;
        "$workspace/install/dozer_audio/lib/dozer_audio/audio_capture_node") module=audio ;;
        "$workspace/install/dozer_perception/lib/dozer_perception/yolo_node.py") module=perception ;;
        "$workspace/install/dozer_perception/lib/dozer_perception/yolo_batch_node.py") module=perception ;;
        "$workspace/install/dozer_fusion/lib/dozer_fusion/fusion_node.py") module=fusion ;;
        "$workspace/install/dozer_rtc_edge/lib/dozer_rtc_edge/rtc_edge") module=rtc ;;
        "$workspace/install/dozer_perception/lib/dozer_perception/detection_viewer.py") module=viewer ;;
        /opt/ros/humble/lib/tf2_ros/static_transform_publisher)
          parent_id=''
          while read -r field value remainder; do
            if [[ "$field" == PPid: ]]; then
              parent_id="$value"
              break
            fi
          done < "$process/status" 2>/dev/null || continue
          if [[ -n "$parent_id" && "$(readlink "/proc/$parent_id/cwd" 2>/dev/null)" == "$workspace" ]]; then
            parent_args=()
            mapfile -d '' -t parent_args < "/proc/$parent_id/cmdline" 2>/dev/null || continue
            if [[ " ${parent_args[*]} " == *' launch dozer_bringup '* ]]; then
              module=tf
            fi
          fi
          ;;
      esac
    done
    if [[ -n "$module" && " ${modules[*]} " == *" $module "* ]]; then
      process_id="${process##*/}"
      running["$module"]+="$process_id "
      if [[ "$module" == perception ]]; then
        if [[ " ${command_args[*]} " == *'/yolo_batch_node.py '* ]]; then
          [[ -z "$running_perception_mode" || "$running_perception_mode" == batch ]] || running_perception_mode=mixed
          [[ "$running_perception_mode" == mixed ]] || running_perception_mode=batch
          camera_names_arg=''
          for argument in "${command_args[@]}"; do
            [[ "$argument" == --camera-names=* ]] && camera_names_arg="${argument#--camera-names=}"
          done
          IFS=, read -r -a batch_camera_names <<< "$camera_names_arg"
          for camera_name in "${batch_camera_names[@]}"; do
            running_perception["$camera_name"]=$(( ${running_perception[$camera_name]:-0} + 1 ))
          done
        else
          [[ -z "$running_perception_mode" || "$running_perception_mode" == single ]] || running_perception_mode=mixed
          [[ "$running_perception_mode" == mixed ]] || running_perception_mode=single
          camera_name=unknown
          for argument in "${command_args[@]}"; do
            if [[ "$argument" == __node:=yolo_* ]]; then
              camera_name="${argument#__node:=yolo_}"
            fi
          done
          case "$camera_name" in
            front_left|front_right|front|rear|left|right) ;;
            *) camera_name=unknown ;;
          esac
          running_perception["$camera_name"]=$(( ${running_perception[$camera_name]:-0} + 1 ))
        fi
      fi
    fi
  done
}

perception_matches_selection() {
  local camera_name
  [[ "$running_perception_mode" == batch ]] || return 1
  (( ${#running_perception[@]} == ${#selected_perception_cameras[@]} )) || return 1
  for camera_name in "${selected_perception_cameras[@]}"; do
    [[ "${running_perception[$camera_name]:-0}" == 1 ]] || return 1
  done
}

prepare_launch() {
  find_running_modules
  local module enabled launch_argument expected_count camera_name
  local -a process_ids
  launch_command=(ros2 launch dozer_bringup dozer.launch.py use_camera:=false image_backend:=shm)
  launch_command+=("perception_cameras:=$perception_cameras")
  launch_command+=("perception_backend:=$perception_backend")
  launch_command+=("radar_names:=$radar_names")
  if [[ -n "$rtc_config" ]]; then
    launch_command+=("rtc_config:=$rtc_config")
  fi
  if [[ "$edge_only" == true ]]; then
    launch_command+=(use_radar:=false use_perception:=false use_fusion:=false
      use_static_tf:=false use_viewer:=false)
  fi
  for module in "${modules[@]}"; do
    enabled=true
    if [[ "$module" == camera ]]; then
      if [[ -n "${running[camera]:-}" ]]; then
        if [[ "$existing" == keep ]]; then
          printf 'Legacy ROS camera nodes are running; direct capture requires an explicit --restart.\n' >&2
          return 1
        fi
        printf 'Stopping legacy camera nodes (PID: %s); edge will own the devices.\n' "${running[camera]% }"
      fi
      continue
    fi
    if [[ "$module" == viewer && "$viewer" == false ]]; then
      launch_command+=(use_viewer:=false)
      continue
    fi
    if [[ "$existing" == keep && -n "${running[$module]:-}" ]]; then
      if [[ "$module" == rtc && ( ! -f /dev/shm/dozer_camera_front_left || ! -f /dev/shm/dozer_camera_front_right ) ]]; then
        printf 'Running edge has no shared camera output; use --restart to activate direct capture.\n' >&2
        return 1
      fi
      if [[ "$module" == rtc && "$edge_only" == false ]]; then
        for camera_name in "${selected_perception_cameras[@]}"; do
          if [[ ! -f "/dev/shm/dozer_camera_$camera_name" ]]; then
            printf 'Running edge has no shared output for %s; use --restart.\n' "$camera_name" >&2
            return 1
          fi
        done
      fi
      if [[ "$module" == perception ]] && ! perception_matches_selection; then
        printf 'Running YOLO cameras do not match %s; use --restart to change or recover the selection.\n' "$perception_cameras" >&2
        return 1
      fi
      expected_count=1
      read -r -a process_ids <<< "${running[$module]}"
      if (( ${#process_ids[@]} < expected_count )); then
        printf '%s is only partially running (%s/%s processes); use --restart to recover the full module.\n' \
          "$module" "${#process_ids[@]}" "$expected_count" >&2
        return 1
      fi
      enabled=false
      printf 'Keeping %s (PID: %s)\n' "$module" "${running[$module]% }"
    elif [[ -n "${running[$module]:-}" ]]; then
      printf 'Restarting %s (PID: %s)\n' "$module" "${running[$module]% }"
    else
      printf 'Starting %s\n' "$module"
    fi
    case "$module" in
      tf) launch_argument=use_static_tf ;;
      rtc) launch_argument=use_rtc_edge ;;
      *) launch_argument="use_$module" ;;
    esac
    launch_command+=("$launch_argument:=$enabled")
  done
}

stop_running_modules() {
  local module process_id
  local -a process_ids=()
  for module in "${modules[@]}"; do
    for process_id in ${running[$module]:-}; do
      process_ids+=("$process_id")
      if kill -0 "$process_id" 2>/dev/null; then
        kill -INT "$process_id" 2>/dev/null || {
          printf 'Cannot stop %s (PID: %s); refusing to start duplicates.\n' "$module" "$process_id" >&2
          return 1
        }
      fi
    done
  done
  for process_id in "${process_ids[@]}"; do
    if ! timeout 15 tail --pid="$process_id" -f /dev/null; then
      printf 'PID %s did not stop within 15 seconds; no new modules started.\n' "$process_id" >&2
      return 1
    fi
  done
  find_running_modules
  if (( ${#running[@]} > 0 )); then
    printf 'Workspace modules are still running or were respawned; no new modules started.\n' >&2
    return 1
  fi
}

build_packages=(dozer_audio dozer_bringup dozer_rtc_edge)
if [[ "$edge_only" == false ]]; then
  build_packages+=(dozer_radar_sr73f dozer_perception dozer_fusion)
fi
build_command=(colcon build --executor sequential --symlink-install --packages-up-to "${build_packages[@]}"
  --cmake-args -DCMAKE_BUILD_TYPE=Release)

if [[ "$dry_run" == true ]]; then
  printf 'Workspace: %s\n' "$workspace"
  printf 'Existing modules: %s\n' "$existing"
  prepare_launch
  if [[ "$build" == true ]]; then
    printf '%q ' "${build_command[@]}"
    printf '\n'
  fi
  printf '%q ' "${launch_command[@]}"
  printf '\n'
  exit 0
fi

# RK3588/LPS3588：GMSL 相机上电后需要先初始化 max9296 解串器（掉电不保留，
# 每次开机都要做）。该脚本同时把 max9296 subdev 的 mbus 格式设为 1920x1080。
if [[ "$camera_profile" == "rk3588-gmsl" && "${DOZER_SKIP_GMSL_INIT:-0}" != "1" \
      && -x "$workspace/config-rk3588/gmsl_init.sh" ]]; then
  printf 'GMSL camera init: %s\n' "$workspace/config-rk3588/gmsl_init.sh"
  "$workspace/config-rk3588/gmsl_init.sh" || printf 'GMSL camera init failed (see above); continuing\n' >&2
fi

ros_setup="$(resolve_ros_setup || true)"
if [[ -z "$ros_setup" ]]; then
  printf 'No ROS 2 installation found (checked ROS_DISTRO and /opt/ros/*/setup.bash).\n' >&2
  exit 1
fi
if [[ "$edge_only" == false ]]; then
  # 判定感知后端：显式指定优先；auto 时按平台自动选择。
  if [[ "$perception_backend" == "auto" ]]; then
    if [[ -d /usr/local/cuda ]]; then
      perception_backend=tensorrt
    elif [[ -f "$workspace/src/perception/dozer_perception/model/yolo11n_int8.rknn" ]]; then
      perception_backend=rknn
    else
      printf 'Cannot determine perception backend: no CUDA and no RKNN model found.\n' >&2
      printf 'Pass --perception-backend tensorrt|rknn explicitly.\n' >&2
      exit 1
    fi
  fi

  if [[ "$perception_backend" == "rknn" ]]; then
    # RK3588：用 RKNN 的独立 venv 解释器，不需要 .venv-gpu / CUDA / TensorRT 引擎。
    rknn_model="$workspace/src/perception/dozer_perception/model/yolo11n_int8.rknn"
    if [[ ! -f "$rknn_model" ]]; then
      printf 'RKNN model missing: %s\n' "$rknn_model" >&2
      printf 'Convert it first (see src/perception/dozer_perception/tools/).\n' >&2
      exit 1
    fi
    rknn_python="${DOZER_RKNN_PYTHON:-$workspace/../.venv-rknn/bin/python}"
    if [[ ! -x "$rknn_python" ]]; then
      rknn_python="/home/neardi/workspace/.venv-rknn/bin/python"
    fi
    if [[ ! -x "$rknn_python" ]]; then
      printf 'Missing RKNN Python environment (.venv-rknn, needs rknn-toolkit-lite2).\n' >&2
      exit 1
    fi
    export DOZER_RKNN_PYTHON="$rknn_python"
    printf 'Perception backend: rknn (RK3588 NPU), python=%s\n' "$rknn_python"
  else
    gpu_python="$workspace/.venv-gpu/bin/python"
    # venv 里的 Python 小版本随机器不同，按实际目录查找 cuDNN 库。
    cudnn_lib=''
    for candidate in "$workspace"/.venv-gpu/lib/python3.*/site-packages/nvidia/cudnn/lib; do
      if [[ -d "$candidate" ]]; then
        cudnn_lib="$candidate"
        break
      fi
    done
    if [[ ! -x "$gpu_python" ]]; then
      printf 'Missing GPU Python environment. Run ./setup_gpu_inference.sh (Jetson/JetPack only);\n' >&2
      printf 'on other platforms use --perception-backend rknn or ./start_edge.sh.\n' >&2
      exit 1
    fi
    if [[ -d "$cudnn_lib" ]]; then
      export LD_LIBRARY_PATH="$cudnn_lib:${LD_LIBRARY_PATH:-}"
    fi
    if ! "$gpu_python" -c 'import cv2, numpy, ultralytics, torch; assert torch.cuda.is_available(); torch.backends.cudnn.enabled = False; assert torch.nn.functional.conv2d(torch.ones(1,1,4,4,device="cuda"), torch.ones(1,1,2,2,device="cuda")).is_cuda' >/dev/null 2>&1; then
      printf 'GPU Python cannot execute CUDA convolution. Check PyTorch/cuDNN installation.\n' >&2
      exit 1
    fi
  fi
fi

set +u
source "$ros_setup"
set -u
cd "$workspace"
if [[ "$build" == true ]]; then
  MAKEFLAGS="${MAKEFLAGS:--j1}" CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-1}" "${build_command[@]}"
fi
if [[ ! -f "$workspace/install/setup.bash" ]]; then
  printf 'Workspace installation missing. Run without --no-build first.\n' >&2
  exit 1
fi
set +u
source "$workspace/install/setup.bash"
set -u
if [[ "$edge_only" == false ]]; then
  if [[ "$perception_backend" == "rknn" ]]; then
    # RKNN 路径：确认模型已安装即可，不需要 TensorRT 引擎与 .venv-gpu。
    rknn_model="$(ros2 pkg prefix --share dozer_perception)/model/yolo11n_int8.rknn"
    if [[ ! -f "$rknn_model" ]]; then
      printf 'Missing RKNN model: %s\n' "$rknn_model" >&2
      exit 1
    fi
  else
    model="$(ros2 pkg prefix --share dozer_perception)/model/best_int8_batch6.engine"
    if [[ ! -f "$model" ]]; then
      printf 'Missing INT8 TensorRT engine: %s\n' "$model" >&2
      exit 1
    fi
    export PATH="$workspace/.venv-gpu/bin:$PATH"
  fi
fi

prepare_launch
if [[ "$existing" == restart ]]; then
  stop_running_modules
fi
if [[ " ${launch_command[*]} " != *':=true '* ]]; then
  printf 'All requested modules are already running; nothing to start.\n'
  exit 0
fi
printf 'Starting missing modules (existing: %s, preview: %s). Press Ctrl+C to stop newly launched modules.\n' "$existing" "$viewer"
exec "${launch_command[@]}"
