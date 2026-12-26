"""Select the AB13X duplex device for the desktop and the Jetson SDL3 driver."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time


CAMERA_INIT_UNIT = "config_gmsl_camera.service"


def wait_for_camera_init(timeout=120):
    """The vendor Type=simple service becomes inactive after successful setup."""
    deadline = time.monotonic() + timeout
    while True:
        output = subprocess.check_output(
            ["systemctl", "--system", "show", CAMERA_INIT_UNIT, "--all",
             "--property=LoadState,ActiveState,Result,ExecMainCode,ExecMainStatus,"
             "ExecMainStartTimestampMonotonic,ExecMainExitTimestampMonotonic"],
            timeout=5, text=True,
        )
        state = dict(line.split("=", 1) for line in output.splitlines() if "=" in line)
        if state.get("LoadState") != "loaded":
            raise RuntimeError(f"无法确认相机初始化服务：{CAMERA_INIT_UNIT}")
        active = state.get("ActiveState")
        if active == "failed" or state.get("Result") != "success":
            raise RuntimeError(f"相机初始化失败：{CAMERA_INIT_UNIT} {state.get('Result')}")
        started = int(state.get("ExecMainStartTimestampMonotonic") or 0)
        exited = int(state.get("ExecMainExitTimestampMonotonic") or 0)
        if active == "inactive" and 0 < started <= exited:
            if state.get("ExecMainCode") != "1" or state.get("ExecMainStatus") != "0":
                raise RuntimeError(f"相机初始化异常退出：{CAMERA_INIT_UNIT}")
            return started
        if time.monotonic() >= deadline:
            raise RuntimeError(f"未确认 {CAMERA_INIT_UNIT} 本次开机已完成初始化")
        time.sleep(1)


def check_camera_results(devices, started):
    # This driver exits 0 even when individual GMSL links failed. Device nodes
    # can still exist. Only accept per-camera success from the latest run.
    output = subprocess.check_output(
        ["journalctl", "--system", "-b", "-u", CAMERA_INIT_UNIT, "--no-pager",
         "-o", "json", "--output-fields=MESSAGE"],
        timeout=5, text=True, errors="replace",
    )
    results = {}
    for line in output.splitlines():
        entry = json.loads(line)
        if int(entry["__MONOTONIC_TIMESTAMP"]) < started:
            continue
        match = re.search(r"\b(video\d+) init (succeed|failed)\b", str(entry.get("MESSAGE", "")))
        if match:
            results[match[1]] = match[2]
    unready = [d for d in devices if results.get(Path(d).name) != "succeed"]
    if unready:
        raise RuntimeError(f"相机初始化失败或无成功记录：{', '.join(unready)}。"
                           f"请检查 journalctl -b -u {CAMERA_INIT_UNIT} 及日志读取权限。")


def camera_devices(workspace, edge_only):
    prefix = workspace / "install" / "dozer_bringup"
    if not prefix.is_dir():
        prefix = workspace / "install"
    config = prefix / "share/dozer_bringup/config/rtc_edge/rtc.cfg"
    edge = json.loads(config.read_text(encoding="utf-8"))["edge"]
    if "config" in edge:
        edge = json.loads((config.parent / edge["config"]).read_text(encoding="utf-8"))
    stereo = edge["stereo_camera"]
    devices = [stereo["left_device"], stereo["right_device"]]
    surround = edge.get("surround_camera", {})
    for name in ("front_device", "rear_device", "left_device", "right_device"):
        if not edge_only or str(surround.get(name, "")).startswith("/dev/video"):
            devices.append(surround[name])
    if any(not re.fullmatch(r"/dev/video\d+", path) for path in devices):
        raise ValueError("当前启动模式需要直接采集的 /dev/video 设备。")
    return devices


def check_devices(devices, edge_only):
    # Do not open or claim the V4L2 devices before RTC starts.
    missing = [d for d in devices if not Path(d).is_char_device()
               or not os.access(d, os.R_OK | os.W_OK)]
    if missing:
        raise RuntimeError(f"相机缺失或无读写权限：{', '.join(missing)}")
    if not edge_only and not Path("/sys/class/net/can0").is_dir():
        raise RuntimeError("未找到雷达接口 can0")


def pactl(*args):
    # JetPack 6 ships PulseAudio 15, which lacks pactl's JSON output.
    return subprocess.check_output(
        ["pactl", *args], env={**os.environ, "LC_ALL": "C"},
        timeout=5, text=True, errors="replace",
    )


def blocks(kind):
    heading = {"cards": "Card", "sinks": "Sink", "sources": "Source"}[kind]
    return re.split(rf"(?m)^{heading} #\d+\s*$", pactl("list", kind))[1:]


def field(block, key):
    match = re.search(rf"(?m)^[ \t]*{re.escape(key)}:[ \t]*(.+)$", block)
    return match.group(1).strip() if match else ""


def select_card():
    for card in blocks("cards"):
        name = field(card, "Name")
        if not name.startswith("alsa_card.") or "ab13x" not in card.lower():
            continue
        # Prefer an analog duplex profile even if the card booted in output-only mode.
        profiles = re.findall(
            r"(?m)^\s*(output:analog-[\w-]+\+input:(?:analog-|mono-)[\w-]+): (.*)$",
            card,
        )
        usable = [p for p, detail in profiles if "available: no" not in detail]
        if usable and field(card, "Active Profile") not in usable:
            profile = next((p for p in usable if p.startswith("output:analog-stereo+")), usable[0])
            pactl("set-card-profile", name, profile)
        return name.removeprefix("alsa_card.")
    raise RuntimeError("未找到 AB13X USB Audio 声卡，请检查 USB 连接及 audio 组权限。")


def endpoint(kind, card):
    prefix = "alsa_output." if kind == "sinks" else "alsa_input."
    matches = []
    for block in blocks(kind):
        name = field(block, "Name")
        suffix = name.removeprefix(prefix + card + ".")
        if (suffix != name and not name.endswith(".monitor")
                and (suffix.startswith("analog-") or suffix == "mono-fallback")):
            matches.append((name, block))
    return next((m for m in matches if ".analog-" in m[0]), matches[0] if matches else None)


def select_port(kind, device, pattern):
    name, block = device
    ports = re.findall(rf"(?m)^\s*({pattern}): (.*)$", block)
    if kind == "sink":
        ports.sort(key=lambda item: item[0] != "analog-output-speaker")
    for port, detail in ports:
        if "not available" in detail or "available: no" in detail:
            continue
        if field(block, "Active Port") != port:
            pactl(f"set-{kind}-port", name, port)
        return name
    # Some USB devices expose only a single PCM with no switchable ports.
    # If the server does advertise a microphone, never fall back to line-in.
    if ports or (kind == "source" and "linein" in field(block, "Active Port")):
        raise RuntimeError(f"{name} 没有可用的目标端口，请检查插头及声卡配置。")
    return name


def configure_audio():
    card = select_card()
    # PulseAudio recreates the sink and source asynchronously on a profile change.
    for _ in range(10):
        sink = endpoint("sinks", card)
        source = endpoint("sources", card)
        if sink and source:
            break
        time.sleep(0.5)
    else:
        raise RuntimeError(f"{card} 未同时提供模拟输出和麦克风，请检查双工配置。")

    sink = select_port("sink", sink, r"analog-output(?:-[\w-]+)?")
    source = select_port("source", source, r"analog-input-(?:[\w-]+-)?mic")
    pactl("set-default-sink", sink)
    pactl("set-default-source", source)
    info = pactl("info")
    if field(info, "Default Sink") != sink or field(info, "Default Source") != source:
        raise RuntimeError("默认音频设备回读不一致。")
    print(f"AB13X 扬声器：{sink}\nAB13X 麦克风：{source}", flush=True)
    return sink, source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--audio-only", action="store_true", help="仅设置默认输入和输出")
    group.add_argument("--edge-only", action="store_true", help="仅启动 RTC、相机和音频")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--check-config", action="store_true", help="仅检查已安装的相机配置")
    action.add_argument("--check-devices", action="store_true", help="检查自启设备并设置音频，不启动节点")
    action.add_argument("--boot", action="store_true", help="等待相机初始化并检查设备，通过后启动")
    args = parser.parse_args()
    if args.audio_only and (args.check_config or args.check_devices or args.boot):
        parser.error("--audio-only 需单独使用")
    workspace = Path(__file__).resolve().parents[1]
    # Verify the server defaults without a per-process override.
    os.environ.pop("PULSE_SINK", None)
    os.environ.pop("PULSE_SOURCE", None)
    try:
        if args.check_config or args.check_devices or args.boot:
            devices = camera_devices(workspace, args.edge_only)
            if args.check_config:
                print("相机配置：" + ", ".join(devices))
                return
            started = wait_for_camera_init(timeout=120 if args.boot else 0)
            check_camera_results(devices, started)
            check_devices(devices, args.edge_only)
        sink, source = configure_audio()
        if args.audio_only or args.check_devices:
            return
        if args.boot:
            # A profile switch can take several seconds. Recheck before exec.
            check_devices(devices, args.edge_only)
    except (OSError, ValueError, KeyError, TypeError, AttributeError,
            RuntimeError, subprocess.SubprocessError) as exc:
        if args.boot:
            # Missing hardware skips this boot without marking the service failed.
            print(f"本次跳过自启：{exc}", file=sys.stderr, flush=True)
            return
        sys.exit(f"预检失败：{exc}")

    # The bundled Jetson SDL3 uses ALSA. Route both directions through libasound's
    # pulse PCM without modifying ~/.asoundrc or other applications' ALSA settings.
    os.environ.update(
        SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE="pulse",
        SDL_AUDIO_ALSA_DEFAULT_RECORDING_DEVICE="pulse",
        PULSE_SINK=sink, PULSE_SOURCE=source,
    )
    script = str(workspace / "start_all.sh")
    command = [script]
    if args.edge_only:
        command.extend(["--no-build", "--edge-only"])
    os.execv(script, command)


if __name__ == "__main__":
    main()
