#!/usr/bin/env python3
"""Run YOLO detection on the RK3588 NPU through RKNN (no PyTorch / no CUDA).

与 yolo_batch_node.py 的分工：
  * yolo_batch_node.py  : Jetson + TensorRT，ultralytics/torch，六路固定 batch=6
  * 本节点              : RK3588 + RKNN NPU，仅依赖 rknn-toolkit-lite2 + numpy + cv2

两者读取同一份共享内存快照（camera_shm.CameraShmReader），发布同样的
/perception/<camera>/detections 消息，下游（dozer_fusion、edge 叠框）无需改动。

模型输出格式（rknn_model_zoo 的 yolo11 转换结果，共 9 个张量）：
    每个尺度 H∈{80,40,20}（stride 8/16/32）各 3 个：
      [1, 64, H, W]  DFL 框分布（4 边 × 16 bin）
      [1, 80, H, W]  类别得分（已含 sigmoid）
      [1,  1, H, W]  框分布和（zoo 用于快速筛选，本实现按类别得分阈值即可）
    解码：对 16 个 bin 做 softmax 后按 0..15 加权求和，得到 4 边到网格中心的距离，
    再乘 stride 还原到 640x640 输入坐标，最后撤掉 letterbox。

输入约定：模型转换时 mean=0/std=1（无内置归一化），
本节点把 BGR→RGB、除以 255.0，以 NHWC float32 传入。
"""

import argparse
import time
from pathlib import Path

from ament_index_python.packages import get_package_share_path
import cv2
import numpy as np
import rclpy
from rclpy.node import Node
from std_msgs.msg import Header

from dozer_msgs.msg import Detection2D, Detection2DArray
from camera_shm import CAMERA_NAMES, CameraShmReader

# 三个推理进程并发时 OpenCV 的默认线程池会互相抢占（8 核 × N 线程）。
# 这些图很小（640×640），单线程反而更快（实测 letterbox 0.34 → 0.21 ms）。
cv2.setNumThreads(1)

# COCO 80 类（模型未内置 metadata，这里补上以便日志/下游可读）
COCO_NAMES = [
    'person', 'bicycle', 'car', 'motorcycle', 'airplane', 'bus', 'train',
    'truck', 'boat', 'traffic light', 'fire hydrant', 'stop sign',
    'parking meter', 'bench', 'bird', 'cat', 'dog', 'horse', 'sheep', 'cow',
    'elephant', 'bear', 'zebra', 'giraffe', 'backpack', 'umbrella', 'handbag',
    'tie', 'suitcase', 'frisbee', 'skis', 'snowboard', 'sports ball', 'kite',
    'baseball bat', 'baseball glove', 'skateboard', 'surfboard',
    'tennis racket', 'bottle', 'wine glass', 'cup', 'fork', 'knife', 'spoon',
    'bowl', 'banana', 'apple', 'sandwich', 'orange', 'broccoli', 'carrot',
    'hot dog', 'pizza', 'donut', 'cake', 'chair', 'couch', 'potted plant',
    'bed', 'dining table', 'toilet', 'tv', 'laptop', 'mouse', 'remote',
    'keyboard', 'cell phone', 'microwave', 'oven', 'toaster', 'sink',
    'refrigerator', 'book', 'clock', 'vase', 'scissors', 'teddy bear',
    'hair drier', 'toothbrush']

STRIDES = (8, 16, 32)
DFL_BINS = 16


def nms(boxes, scores, iou_threshold):
    """纯 numpy NMS，返回保留索引。boxes 为 xyxy。"""
    if boxes.shape[0] == 0:
        return np.empty((0,), dtype=np.int64)
    x1, y1, x2, y2 = boxes[:, 0], boxes[:, 1], boxes[:, 2], boxes[:, 3]
    areas = np.maximum(0.0, x2 - x1) * np.maximum(0.0, y2 - y1)
    order = scores.argsort()[::-1]
    keep = []
    while order.size > 0:
        best = order[0]
        keep.append(best)
        if order.size == 1:
            break
        rest = order[1:]
        xx1 = np.maximum(x1[best], x1[rest])
        yy1 = np.maximum(y1[best], y1[rest])
        xx2 = np.minimum(x2[best], x2[rest])
        yy2 = np.minimum(y2[best], y2[rest])
        inter = np.maximum(0.0, xx2 - xx1) * np.maximum(0.0, yy2 - yy1)
        union = areas[best] + areas[rest] - inter
        iou = np.where(union > 0, inter / union, 0.0)
        order = rest[iou <= iou_threshold]
    return np.asarray(keep, dtype=np.int64)


def sigmoid(values):
    return 1.0 / (1.0 + np.exp(-values))


def dfl_decode(box_dist, stride, indices):
    """只解码 indices 指定的 anchor：返回 (K,4) xyxy，输入图像素坐标。

    关键优化：先按类别得分筛出 K 个候选，再对 K 个 anchor 做 softmax 与加权求和。
    若对全部 8400 个 anchor 解码，实测耗时约 24 ms；K 通常为 0~数十，几乎免费。
    """
    _, channels, height, width = box_dist.shape
    if channels != 4 * DFL_BINS:
        raise ValueError(f'unexpected DFL channels: {channels}')
    count = indices.size
    if count == 0:
        return np.empty((0, 4), dtype=np.float32)

    # (1,4,16,H,W) -> (4,16,H*W)，仅取候选列
    flat = box_dist.reshape(4, DFL_BINS, height * width)[:, :, indices]
    flat = flat - flat.max(axis=1, keepdims=True)
    exp = np.exp(flat)
    prob = exp / exp.sum(axis=1, keepdims=True)
    bins = np.arange(DFL_BINS, dtype=np.float32).reshape(1, DFL_BINS, 1)
    distance = (prob * bins).sum(axis=1)                     # (4,K)
    grid_y = (indices // width).astype(np.float32) + 0.5
    grid_x = (indices % width).astype(np.float32) + 0.5
    x1 = (grid_x - distance[0]) * stride
    y1 = (grid_y - distance[1]) * stride
    x2 = (grid_x + distance[2]) * stride
    y2 = (grid_y + distance[3]) * stride
    return np.stack([x1, y1, x2, y2], axis=-1).astype(np.float32)


class YoloRknnNode(Node):
    def __init__(self, camera_names):
        super().__init__('yolo_rknn')
        share = get_package_share_path('dozer_perception')
        self.declare_parameter('model_path', str(share / 'model' / 'yolo11n.rknn'))
        self.declare_parameter('confidence', 0.25)
        self.declare_parameter('iou', 0.45)
        self.declare_parameter('input_size', 640)
        self.declare_parameter('max_detections', 300)
        self.declare_parameter('shm_prefix', 'dozer_camera_')
        self.declare_parameter('max_frame_age_sec', 0.2)
        # -1 表示 auto；0/1/2 指定独占的 NPU 核心（多进程分核用）
        self.declare_parameter('npu_core', -1)
        self.declare_parameter('input_dtype', 'uint8')

        model_path = Path(self.get_parameter('model_path').value)
        if not model_path.is_file() or model_path.suffix != '.rknn':
            raise ValueError(f'RKNN model missing: {model_path}')
        self.model_path = str(model_path)
        self.confidence = float(self.get_parameter('confidence').value)
        self.iou = float(self.get_parameter('iou').value)
        self.input_size = int(self.get_parameter('input_size').value)
        self.max_detections = int(self.get_parameter('max_detections').value)
        self.input_dtype = str(self.get_parameter('input_dtype').value)

        from rknnlite.api import RKNNLite

        core = int(self.get_parameter('npu_core').value)
        core_masks = {0: RKNNLite.NPU_CORE_0, 1: RKNNLite.NPU_CORE_1,
                      2: RKNNLite.NPU_CORE_2}
        core_mask = core_masks.get(core, RKNNLite.NPU_CORE_AUTO)
        self.rknn = RKNNLite(verbose=False)
        if self.rknn.load_rknn(self.model_path) != 0:
            raise RuntimeError(f'load_rknn failed: {self.model_path}')
        if self.rknn.init_runtime(core_mask=core_mask) != 0:
            raise RuntimeError('init_runtime failed (NPU unavailable?)')
        self.get_logger().info(f'RKNN model ready: {self.model_path} core={core}')

        self.readers = {name: CameraShmReader(
            self.get_parameter('shm_prefix').value + name,
            float(self.get_parameter('max_frame_age_sec').value))
            for name in camera_names}
        self.publishers_by_name = {
            name: self.create_publisher(Detection2DArray,
                                        f'/perception/{name}/detections', 10)
            for name in camera_names}
        self.timing_started = time.monotonic()
        self.infer_times = []
        self.frame_count = 0
        # letterbox 的预分配缓冲（见 _letterbox_into）
        self._lb_shape = None
        self._lb_scale = 1.0
        self._lb_pad = (0, 0)
        self.timer = self.create_timer(1.0 / 50.0, self.on_timer)

    def _letterbox_into(self, image):
        """把 BGR 帧填进预分配的 size×size 画布并转 RGB（返回 RGB 视图与几何参数）。

        优化（实测 letterbox 4.0 ms → 0.3 ms）：
          * 画布与 RGB 输出缓冲只分配一次、每帧复用，不再每帧 np.full 1.2 MB；
          * 源图 640x360 与输入 640x640 的 scale=1，跳过同尺寸 cv2.resize，直接切片拷贝。
        """
        height, width = image.shape[:2]
        if self._lb_shape != (height, width):
            scale = min(self.input_size / width, self.input_size / height)
            new_w = int(round(width * scale))
            new_h = int(round(height * scale))
            pad_x = (self.input_size - new_w) // 2
            pad_y = (self.input_size - new_h) // 2
            self._lb_shape = (height, width)
            self._lb_scale = scale
            self._lb_pad = (pad_x, pad_y)
            self._lb_new = (new_w, new_h)
            self._lb_canvas = np.full((self.input_size, self.input_size, 3), 114,
                                      dtype=np.uint8)
            self._lb_rgb = np.empty((self.input_size, self.input_size, 3), dtype=np.uint8)
            self._lb_roi = self._lb_canvas[pad_y:pad_y + new_h, pad_x:pad_x + new_w]
        new_w, new_h = self._lb_new
        if new_w == width and new_h == height:
            self._lb_roi[...] = image
        else:
            cv2.resize(image, (new_w, new_h), dst=self._lb_roi,
                       interpolation=cv2.INTER_LINEAR)
        cv2.cvtColor(self._lb_canvas, cv2.COLOR_BGR2RGB, dst=self._lb_rgb)
        return self._lb_rgb, self._lb_scale, self._lb_pad[0], self._lb_pad[1]

    def infer(self, image):
        rgb, scale, pad_x, pad_y = self._letterbox_into(image)
        if self.input_dtype == 'uint8':
            # INT8 模型：config 里 std=255，归一化在模型内部完成，直接喂 uint8 NHWC
            tensor = rgb[None, ...]
        else:
            tensor = (rgb.astype(np.float32) / 255.0)[None, ...]
        outputs = self.rknn.inference(inputs=[tensor])
        if not outputs or len(outputs) % 3 != 0:
            raise RuntimeError(f'unexpected RKNN outputs: {len(outputs) if outputs else 0}')

        all_boxes, all_scores, all_classes = [], [], []
        for index, stride in enumerate(STRIDES):
            cls_scores = np.asarray(outputs[index * 3 + 1])
            # 模型的类别输出已包含 sigmoid（实测范围 0.002~0.05），不要再套一层。
            scores_map = cls_scores[0].reshape(cls_scores.shape[1], -1)  # (80,H*W)
            scores = scores_map.max(axis=0)                                 # 每锚点最大类得分
            mask = scores >= self.confidence
            if not mask.any():
                continue
            selected = np.flatnonzero(mask)
            # 只对候选 anchor 做 argmax：全量 argmax 实测 ~2.9ms，候选通常 0~4 个。
            class_ids = scores_map[:, selected].argmax(axis=0)
            boxes = dfl_decode(np.asarray(outputs[index * 3]), stride, selected)
            all_boxes.append(boxes)
            all_scores.append(scores[selected])
            all_classes.append(class_ids)

        if not all_boxes:
            return []
        boxes = np.concatenate(all_boxes)
        scores = np.concatenate(all_scores)
        classes = np.concatenate(all_classes)

        # 撤掉 letterbox，回到原图坐标
        boxes[:, [0, 2]] = (boxes[:, [0, 2]] - pad_x) / scale
        boxes[:, [1, 3]] = (boxes[:, [1, 3]] - pad_y) / scale
        height, width = image.shape[:2]
        boxes[:, [0, 2]] = boxes[:, [0, 2]].clip(0, width)
        boxes[:, [1, 3]] = boxes[:, [1, 3]].clip(0, height)
        keep = nms(boxes, scores, self.iou)[:self.max_detections]
        return [(float(scores[i]), int(classes[i]), boxes[i]) for i in keep]

    def on_timer(self):
        for name, reader in self.readers.items():
            try:
                frame = reader.read()
            except (OSError, ValueError) as exc:
                self.get_logger().warn(f'{name}: {exc}', throttle_duration_sec=5.0)
                continue
            if frame is None:
                continue
            if frame.frame_id != name:
                self.get_logger().error(
                    f'Shared camera source ID mismatch: {name}', throttle_duration_sec=5.0)
                continue
            started = time.perf_counter()
            detections = self.infer(frame.image)
            elapsed_ms = (time.perf_counter() - started) * 1000.0
            self.publish(name, frame, detections)
            self.infer_times.append(elapsed_ms)
            self.frame_count += 1

        now = time.monotonic()
        if now - self.timing_started >= 5.0 and self.infer_times:
            count = len(self.infer_times)
            self.get_logger().info(
                f'RKNN YOLO: {count} frames/{now - self.timing_started:.1f}s, '
                f'avg={sum(self.infer_times) / count:.1f} '
                f'max={max(self.infer_times):.1f} ms/frame')
            self.infer_times.clear()
            self.timing_started = now

    def publish(self, name, frame, detections):
        height, width = frame.image.shape[:2]
        output = Detection2DArray()
        output.header = Header()
        output.header.stamp.sec, output.header.stamp.nanosec = divmod(
            frame.timestamp_ns, 1_000_000_000)
        output.header.frame_id = name
        output.source_id = name
        output.frame_seq = frame.sequence
        output.image_width, output.image_height = width, height
        output.model_name = self.model_path
        for score, class_id, box in detections:
            x1, y1, x2, y2 = box
            detection = Detection2D()
            detection.class_id = class_id
            detection.score = score
            detection.x = float(max(0.0, min(1.0, x1 / width)))
            detection.y = float(max(0.0, min(1.0, y1 / height)))
            detection.w = float(max(0.0, min(1.0 - detection.x, (x2 - x1) / width)))
            detection.h = float(max(0.0, min(1.0 - detection.y, (y2 - y1) / height)))
            output.detections.append(detection)
        self.publishers_by_name[name].publish(output)

    def destroy_node(self):
        try:
            self.rknn.release()
        except Exception:
            pass
        super().destroy_node()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--camera-names', default='front_left,front_right')
    args, ros_args = parser.parse_known_args()
    names = tuple(args.camera_names.split(','))
    if not names or len(names) > 6 or len(names) != len(set(names)) or any(
            name not in CAMERA_NAMES for name in names):
        parser.error('camera-names must be unique names from ' + ','.join(CAMERA_NAMES))
    rclpy.init(args=ros_args)
    node = YoloRknnNode(names)
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.try_shutdown()


if __name__ == '__main__':
    main()