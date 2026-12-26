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


def _system_camera_init_state():
    """Return the system camera-init unit state, or None when it is absent."""
    try:
        result = subprocess.run(
            [
                "systemctl", "show", CAMERA_INIT_UNIT,
                "--property=LoadState,ActiveState,ExecMainStatus,"
                "ExecMainExitTimestampMonotonic",
            ],
            check=False,
            capture_output=True,
            timeout=5,
            text=True,
            errors="replace",
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if result.returncode != 0:
        return None
    state = {}
    for line in result.stdout.splitlines():
        key, separator, value = line.partition("=")
        if separator:
            state[key] = value
    if state.get("LoadState") == "not-found":
        return None
    return state


def wait_for_camera_init():
    """Wait for the vendor system service to finish this boot's camera setup."""
    for attempt in range(121):
        state = _system_camera_init_state()
        if state is None:
            # Development machines and boards without the vendor camera service
            # keep the previous behavior. The service is present on the target
            # Jetson image and is checked when it is available.
            return
        if (state.get("ExecMainExitTimestampMonotonic")
                and state.get("ExecMainStatus") == "0"):
            print(f"相机初始化服务已完成：{CAMERA_INIT_UNIT}", flush=True)
            return
        if attempt == 120:
            raise RuntimeError(
                f"等待 {CAMERA_INIT_UNIT} 完成超时，请检查 systemctl status "
                f"{CAMERA_INIT_UNIT}"
            )
        if attempt % 10 == 0:
            print(f"等待相机初始化服务：{CAMERA_INIT_UNIT}", flush=True)
        time.sleep(1)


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
    if any(not str(path).startswith("/dev/video") for path in devices):
        raise ValueError("当前启动模式需要直接采集的 /dev/video 设备。")
    return devices


def wait_for_cameras(devices):
    # Do not open or claim the V4L2 devices before RTC starts.
    for attempt in range(31):
        missing = [d for d in devices if not os.access(d, os.R_OK | os.W_OK)]
        if not missing:
            return
        if attempt == 30:
            sys.exit(f"相机等待超时，请检查连接和 video 组权限：{', '.join(missing)}")
        if attempt % 10 == 0:
            print(f"等待相机：{', '.join(missing)}", flush=True)
        time.sleep(1)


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
        if (name.startswith(prefix + card + ".") and not name.endswith(".monitor")
                and "iec958" not in name):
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


def wait_for_audio(wait):
    while True:
        try:
            return configure_audio()
        except (RuntimeError, subprocess.SubprocessError) as exc:
            if not wait:
                sys.exit(f"音频未就绪：{exc}")
            print(f"等待 AB13X，10 秒后重试：{exc}", file=sys.stderr, flush=True)
            time.sleep(10)
        except OSError as exc:
            sys.exit(f"无法运行 pactl：{exc}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--audio-only", action="store_true", help="仅设置默认输入和输出")
    group.add_argument("--edge-only", action="store_true", help="仅启动 RTC、相机和音频")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--check-config", action="store_true", help="仅检查已安装的相机配置")
    action.add_argument("--boot", action="store_true", help="开机时等待音频服务、USB 声卡和相机就绪")
    args = parser.parse_args()
    if args.audio_only and (args.check_config or args.boot):
        parser.error("--audio-only 需单独使用")
    workspace = Path(__file__).resolve().parents[1]
    if args.check_config or args.boot:
        try:
            devices = camera_devices(workspace, args.edge_only)
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
            sys.exit(f"车端相机配置无效：{exc}")
        if args.check_config:
            print("相机配置：" + ", ".join(devices))
            return

    # Verify the server defaults without a per-process override.
    os.environ.pop("PULSE_SINK", None)
    os.environ.pop("PULSE_SOURCE", None)
    if args.boot:
        try:
            wait_for_camera_init()
        except RuntimeError as exc:
            sys.exit(str(exc))
    sink, source = wait_for_audio(args.boot)
    if args.audio_only:
        return
    if args.boot:
        wait_for_cameras(devices)

    # The bundled Jetson SDL3 uses ALSA. Route both directions through libasound's
    # pulse PCM without modifying ~/.asoundrc or other applications' ALSA settings.
    os.environ.update(
        SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE="pulse",
        SDL_AUDIO_ALSA_DEFAULT_RECORDING_DEVICE="pulse",
        PULSE_SINK=sink, PULSE_SOURCE=source,
    )
    command = ["bash", str(workspace / "start_all.sh"), "--no-build", "--headless"]
    if args.edge_only:
        command.append("--edge-only")
    os.execv("/bin/bash", command)


if __name__ == "__main__":
    main()
