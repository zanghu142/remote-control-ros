#!/usr/bin/env bash
# LPS3588 GMSL2 相机初始化（RK3588 / LPS3588，2026-12-24 适配）
#
# 这台机器外接 GMSL 相机（不是 AHD）。GMSL 相机出图前需要两步，掉电后不保留：
#   1) 厂商 max9296_config_x2_new.sh 配置 max9296 解串器（Link / Pipe / VC）
#   2) 把 max9296 subdev 的 mbus 格式设为传感器实际输出的 1920x1080
#      （驱动 ch_info 默认 1920x1536，是 3MP 模组；这台是 2MP 1920x1080，
#        不改 subdev 格式 rkcif 会持续报 "size err" 并拿不到帧）
#
# 用法（需要 sudo，直接用 root 跑也可）:
#   sudo ./config-rk3588/gmsl_init.sh
#   或: sudo ./config-rk3588/gmsl_init.sh 9:48 11:6c   # 自定义 i2c-总线:地址 列表
#
# 默认只初始化已确认接相机的 GMSL1/GMSL2 解串器（i2c-9 / 0x48）。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VENDOR="${HERE}/max9296_config_x2_new.sh"

if [[ $# -gt 0 ]]; then
  DESERS=("$@")
else
  DESERS=("9:48")
fi

# 1) 厂商 max9296 初始化（每个解串器一对 GMSL 口）
for spec in "${DESERS[@]}"; do
  bus="${spec%%:*}"
  addr="${spec##*:}"
  echo "[gmsl_init] max9296 init: i2c-${bus} 0x${addr}"
  sudo bash "$VENDOR" -s "$bus" -a "$addr" > "/tmp/gmsl_max9296_${bus}.log" 2>&1 || true
  echo "[gmsl_init]   i2ctransfer errors: $(grep -c Error "/tmp/gmsl_max9296_${bus}.log" || true) (无相机时会有 serializer 应答错误，属正常)"
done

# 2) max9296 subdev mbus 格式 → 1920x1080（2MP ISX031）
#    media2 = rkcif-mipi-lvds2 = video22-25 = max9296a (9-0048)
#    media3 = rkcif-mipi-lvds3 = video33-43 = max9296b (10-0068)
#    media4 = rkcif-mipi-lvds4 = video44-54 = max9296c (11-006c)
for spec in "2:9-0048" "3:10-0068" "4:11-006c"; do
  media="${spec%%:*}"
  subdev="${spec##*:}"
  media-ctl -d "/dev/media${media}" \
    --set-v4l2 "\"m00_b_max9296 ${subdev}\":0 [fmt:UYVY8_2X8/1920x1080 field:none]" >/dev/null 2>&1 || true
  echo "[gmsl_init] media${media} max9296 ${subdev} fmt -> UYVY8_2X8/1920x1080"
done

echo "[gmsl_init] done"
