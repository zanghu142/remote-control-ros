#!/usr/bin/env python3
"""从 edge 的共享内存快照采集 RKNN INT8 量化校准帧。

输出：目标目录下的 000.jpg..N.jpg（640x360 BGR）+ dataset.txt（每行一个文件名）。
量化时 rknn 会按 config 的 mean/std 归一化，因此这里保存原始彩色图即可。
"""

import os
import sys
import time

import cv2
import numpy as np

SHM_DIR = '/dev/shm'
CAMERAS = ['front_left', 'front_right', 'front', 'rear', 'left', 'right']
HEADER_SIZE = 88


def read_i420(name):
    path = os.path.join(SHM_DIR, f'dozer_camera_{name}')
    try:
        with open(path, 'rb') as handle:
            data = handle.read()
    except FileNotFoundError:
        return None
    payload = data[HEADER_SIZE:]
    expected = 640 * 360 * 3 // 2
    if len(payload) < expected:
        return None
    return np.frombuffer(payload[:expected], dtype=np.uint8).reshape(540, 640)


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else '/home/neardi/workspace/rknn_work/calib'
    want = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    os.makedirs(out_dir, exist_ok=True)

    saved = 0
    last_seq = {}
    deadline = time.monotonic() + 120
    while saved < want and time.monotonic() < deadline:
        for name in CAMERAS:
            if saved >= want:
                break
            planes = read_i420(name)
            if planes is None:
                continue
            # 用像素和做去重，避免同一帧重复保存
            key = (name, int(planes[::37].sum()))
            if last_seq.get(name) == key[1]:
                continue
            last_seq[name] = key[1]
            bgr = cv2.cvtColor(planes, cv2.COLOR_YUV2BGR_I420)
            target = os.path.join(out_dir, f'{saved:03d}.jpg')
            cv2.imwrite(target, bgr, [int(cv2.IMWRITE_JPEG_QUALITY), 92])
            saved += 1
            if saved % 20 == 0:
                print(f'  已保存 {saved} 帧', flush=True)
        time.sleep(0.05)

    dataset = os.path.join(out_dir, 'dataset.txt')
    with open(dataset, 'w') as handle:
        for index in range(saved):
            handle.write(os.path.join(out_dir, f'{index:03d}.jpg') + '\n')
    print(f'校准帧 {saved} 张，数据集清单: {dataset}')
    return 0 if saved >= 20 else 1


if __name__ == '__main__':
    sys.exit(main())