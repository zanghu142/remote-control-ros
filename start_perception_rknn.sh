#!/usr/bin/env bash
# 按 NPU 核心数把六路相机分给多个推理进程，各自独占一个 NPU 核心。
#
# 为什么必须多进程：单次 RKNN 推理无法跨核拆分（实测 1/2/3 核掩码单次耗时都是 ~70ms），
# 只有多个进程各自绑核才能并行使总吞吐接近线性（实测 3 核 2.84x）。
#
# 用法:
#   ./start_perception_rknn.sh                 # 三进程三核，六路均分（默认）
#   ./start_perception_rknn.sh --workers 3     # 指定进程数
#   ./start_perception_rknn.sh --cameras front_left,front   # 只跑部分相机
#   ./start_perception_rknn.sh --model <int8|fp16>
set -u

workspace="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$workspace" || exit 1

ROS_SETUP="/opt/ros/${ROS_DISTRO:-jazzy}/setup.bash"
[ -f "$ROS_SETUP" ] || ROS_SETUP=/opt/ros/humble/setup.bash

PYTHON="${DOZER_RKNN_PYTHON:-$workspace/../.venv-rknn/bin/python}"
if [ ! -x "$PYTHON" ]; then
  PYTHON="/home/neardi/workspace/.venv-rknn/bin/python"
fi
if [ ! -x "$PYTHON" ]; then
  printf '未找到 RKNN 推理用 Python 环境，请先创建 .venv-rknn 并安装 rknn-toolkit-lite2\n' >&2
  exit 1
fi

workers=3
cameras="front_left,front_right,front,rear,left,right"
model_kind="int8"

while (( $# > 0 )); do
  case "$1" in
    --workers) workers="$2"; shift 2 ;;
    --cameras) cameras="$2"; shift 2 ;;
    --model) model_kind="$2"; shift 2 ;;
    -h|--help)
      printf '%s\n' \
        'Usage: ./start_perception_rknn.sh [--workers N] [--cameras list] [--model int8|fp16]' \
        '  --workers N    推理进程数（每个独占一个 NPU 核，默认 3）' \
        '  --cameras      逗号分隔的相机名单（默认六路）' \
        '  --model        int8（默认，快）或 fp16（准）'
      exit 0 ;;
    *) printf '未知参数: %s\n' "$1" >&2; exit 2 ;;
  esac
done

case "$model_kind" in
  int8) model_name="yolo11n_int8.rknn" ;;
  fp16) model_name="yolo11n.rknn" ;;
  *) printf -- '--model 只支持 int8 或 fp16\n' >&2; exit 2 ;;
esac

IFS=, read -r -a camera_list <<< "$cameras"
count=${#camera_list[@]}
if (( count == 0 )); then
  printf '相机名单为空\n' >&2
  exit 2
fi
if (( workers < 1 )); then
  printf -- '--workers 至少为 1\n' >&2
  exit 2
fi
if (( workers > 3 )); then
  printf '本机只有 3 个 NPU 核心，--workers 最多 3\n' >&2
  exit 2
fi

# shellcheck disable=SC1090
set +u
source "$ROS_SETUP"
source "$workspace/install/setup.bash"
set -u

model_path="$(ros2 pkg prefix --share dozer_perception)/model/$model_name"
if [ ! -f "$model_path" ]; then
  printf '模型不存在: %s\n' "$model_path" >&2
  exit 1
fi

node="$workspace/install/dozer_perception/lib/dozer_perception/yolo_rknn_node.py"
if [ ! -f "$node" ]; then
  printf '推理节点未安装: %s\n' "$node" >&2
  exit 1
fi

printf 'RKNN 推理: %d 进程 / %d 路相机，模型 %s\n' "$workers" "$count" "$model_name"

pids=()
for ((i = 0; i < workers; i++)); do
  # 把相机轮转分配给各进程
  subset=()
  for ((j = i; j < count; j += workers)); do
    subset+=("${camera_list[$j]}")
  done
  [ ${#subset[@]} -eq 0 ] && continue
  names=$(IFS=,; printf '%s' "${subset[*]}")
  printf '  worker%d: core%d ← %s\n' "$i" "$i" "$names"
  "$PYTHON" "$node" --camera-names "$names" \
    --ros-args -p "model_path:=$model_path" -p npu_core:="$i" -p input_dtype:=uint8 \
    > "/tmp/yolo_rknn_w${i}.log" 2>&1 &
  pids+=($!)
done

trap 'printf "\n停止所有推理进程...\n"; for pid in "${pids[@]}"; do kill -INT "$pid" 2>/dev/null; done; wait' INT TERM
wait