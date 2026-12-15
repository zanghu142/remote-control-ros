#!/usr/bin/env bash
set -eo pipefail

workspace="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
setup="$workspace/install/setup.bash"
console="$workspace/install/dozer_rtc_console/lib/dozer_rtc_console/rtc_console"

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

if [[ ! -r "$setup" || ! -x "$console" ]]; then
  (
    cd "$workspace"
    ros_setup="$(resolve_ros_setup)" || {
      printf 'No ROS 2 installation found (checked ROS_DISTRO and /opt/ros/*/setup.bash).\n' >&2
      exit 1
    }
    source "$ros_setup"
    MAKEFLAGS="${MAKEFLAGS:--j1}" CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-1}" \
      colcon build --executor sequential --symlink-install --packages-up-to dozer_rtc_console \
        --cmake-args -DCMAKE_BUILD_TYPE=Release
  )
fi

source "$setup"
exec ros2 run dozer_rtc_console rtc_console "$@"
