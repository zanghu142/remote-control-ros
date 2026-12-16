#!/usr/bin/env bash
# 用「含真实目标的图像」重新做 INT8 校准，修复类别分支分数被压缩的问题。
#
# 背景：首次量化只用 121 张办公室场景（无 COCO 目标），类别分支动态范围估计偏小，
# 导致真实检测的置信度被截断在 0.5 左右（fp16 正常可到 0.94）。
# 本次把 bus.jpg（含 person/bus）与相机帧混合作为校准集，让量化器见到高分段。
set -u

WORK=/home/neardi/workspace/rknn_work
VD=/home/neardi/workspace/.venv-rknn-convert
CALIB=$WORK/calib_mix
LOG=/tmp/rknn_mix.log

exec >> "$LOG" 2>&1
echo "=================== $(date) 混合校准开始 ==================="

rm -rf "$CALIB"
mkdir -p "$CALIB"

# 1) 目标丰富的图像：把 bus.jpg 切片/缩放成多尺度，覆盖不同目标尺寸
python3 - "$CALIB" <<'PY'
import sys
import cv2
import numpy as np

out = sys.argv[1]
image = cv2.imread('/tmp/bus.jpg')
if image is None:
    print('缺少 /tmp/bus.jpg')
    sys.exit(1)
height, width = image.shape[:2]
index = 0
for scale in (1.0, 0.75, 0.5):
    resized = cv2.resize(image, (int(width * scale), int(height * scale)))
    cv2.imwrite(f'{out}/obj_{index:03d}.jpg', resized)
    index += 1
# 裁切若干区域，让目标落在不同位置与大小
for crop_scale in (0.6, 0.45, 0.35):
    ch, cw = int(height * crop_scale), int(width * crop_scale)
    for y in (0, height - ch):
        for x in (0, width - cw):
            cv2.imwrite(f'{out}/obj_{index:03d}.jpg', image[y:y + ch, x:x + cw])
            index += 1
print(f'目标图像 {index} 张')
PY

# 2) 相机实景帧
cd /home/neardi/workspace/remote-control-ros || exit 1
set +u
source /opt/ros/jazzy/setup.bash
source install/setup.bash
pkill -9 -f 'lib/dozer_rtc_edge/rtc_edge' 2>/dev/null
sleep 1
rm -f /dev/shm/dozer_camera_*
ros2 run dozer_rtc_edge rtc_edge --config config-rk3588/rtc.cfg > /tmp/e_mix.log 2>&1 &
sleep 9
/home/neardi/workspace/.venv-rknn/bin/python /tmp/capture_calib.py "$CALIB" 100
pkill -9 -f 'lib/dozer_rtc_edge/rtc_edge' 2>/dev/null

# 3) 生成 dataset.txt（目标图放前面，确保被采样到）
python3 - "$CALIB" <<'PY'
import glob
import os
import sys

calib = sys.argv[1]
obj = sorted(glob.glob(os.path.join(calib, 'obj_*.jpg')))
cam = sorted(glob.glob(os.path.join(calib, '[0-9][0-9][0-9].jpg')))
files = obj + cam
with open(os.path.join(calib, 'dataset.txt'), 'w') as handle:
    for path in files:
        handle.write(path + '\n')
print(f'校准集: 目标图 {len(obj)} + 相机帧 {len(cam)} = {len(files)}')
PY

# 4) 重新 INT8 转换
# shellcheck disable=SC1091
source "$VD/bin/activate"
python - "$WORK/zoo_yolo11n.onnx" "$WORK/yolo11n_int8_mix.rknn" "$CALIB/dataset.txt" <<'PY'
import sys
from rknn.api import RKNN

onnx_path, out_path, dataset = sys.argv[1], sys.argv[2], sys.argv[3]
rknn = RKNN(verbose=False)
print('config ret =', rknn.config(mean_values=[[0.0, 0.0, 0.0]],
                                  std_values=[[255.0, 255.0, 255.0]],
                                  target_platform='rk3588', optimization_level=3))
ret = rknn.load_onnx(model=onnx_path)
print('load_onnx ret =', ret)
if ret != 0:
    sys.exit('LOAD_FAILED')
ret = rknn.build(do_quantization=True, dataset=dataset)
print('build ret =', ret)
if ret != 0:
    sys.exit('BUILD_FAILED')
ret = rknn.export_rknn(out_path)
print('export ret =', ret)
if ret != 0:
    sys.exit('EXPORT_FAILED')
rknn.release()
print('MIX_CONVERT_OK')
PY

ls -lh "$WORK/yolo11n_int8_mix.rknn" 2>/dev/null || echo "NO_OUTPUT"
echo "=================== $(date) 结束 ==================="