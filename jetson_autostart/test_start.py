"""Run with python3 -m unittest discover -s jetson_autostart."""

import io
import json
import os
import subprocess
from pathlib import Path
import tempfile
import unittest
from unittest.mock import call, patch

import start


CARD = "usb-Generic_AB13X_USB_Audio-00"
SINK = f"alsa_output.{CARD}.analog-stereo"
SOURCE = f"alsa_input.{CARD}.mono-fallback"
DUPLEX = "output:analog-stereo+input:mono-fallback"
CARDS = f"""Card #0
    Name: alsa_card.platform-tegra
Card #3
    Name: alsa_card.{CARD}
    Profiles:
        output:analog-stereo+input:analog-stereo: Stereo (available: no)
        {DUPLEX}: Analog Stereo Output + Mono Input (available: yes)
    Active Profile: output:analog-stereo
"""
SINKS = f"""Sink #1
    Name: alsa_output.{CARD}.iec958-stereo
Sink #2
    Name: {SINK}
"""
MONITORS = f"""Source #0
    Name: {SINK}.monitor
Source #1
    Name: alsa_input.{CARD}.mono-fallback.monitor
Source #2
    Name: alsa_input.{CARD}-01.mono-fallback
"""
SOURCES = MONITORS + f"Source #3\n    Name: {SOURCE}\n"
INFO = f"Default Sink: {SINK}\nDefault Source: {SOURCE}\n"


SUCCESS = """LoadState=loaded
ActiveState=inactive
Result=success
ExecMainCode=1
ExecMainStatus=0
ExecMainStartTimestampMonotonic=100
ExecMainExitTimestampMonotonic=200
"""


def log_line(message, timestamp=150):
    return json.dumps({"__MONOTONIC_TIMESTAMP": str(timestamp), "MESSAGE": message})


class BootTests(unittest.TestCase):
    @patch("start.time.sleep")
    @patch("start.subprocess.check_output")
    def test_waits_for_real_exit_not_zero_timestamp(self, output, sleep):
        pending = SUCCESS.replace("=100", "=0").replace("=200", "=0")
        output.side_effect = [pending, SUCCESS.replace("=inactive", "=active"), SUCCESS]
        self.assertEqual(start.wait_for_camera_init(), 100)
        self.assertEqual(sleep.call_count, 2)

    @patch("start.subprocess.check_output")
    def test_unconfirmed_camera_init_never_passes(self, output):
        for state in ("LoadState=not-found", "", SUCCESS.replace("=success", "=exit-code"),
                      SUCCESS.replace("=inactive", "=failed"), SUCCESS.replace("Status=0", "Status=1"),
                      SUCCESS.replace("Code=1", "Code=2"), SUCCESS.replace("=200", "=0")):
            with self.subTest(state=state), self.assertRaises(RuntimeError):
                output.return_value = state
                start.wait_for_camera_init(timeout=0)

    @patch("start.subprocess.check_output")
    def test_vendor_returns_zero_despite_missing_camera(self, output):
        output.return_value = "\n".join([
            log_line("video0 init succeed !"), log_line("video4 init succeed !", 80),
            log_line("video4 init failed or no camera !"), log_line("video5 init succeed !", 90),
            log_line("video6 init failed or no camera !")])
        start.check_camera_results(["/dev/video0"], 100)
        with self.assertRaisesRegex(RuntimeError, "video4, /dev/video5"):
            start.check_camera_results(["/dev/video0", "/dev/video4", "/dev/video5"], 100)

    def test_camera_config_in_both_colcon_layouts(self):
        config = Path(__file__).resolve().parents[1] / "src/system/dozer_bringup/config/rtc_edge"
        for prefix in ("install", "install/dozer_bringup"):
            with self.subTest(prefix=prefix), tempfile.TemporaryDirectory() as directory:
                workspace = Path(directory)
                target = workspace / prefix / "share/dozer_bringup/config/rtc_edge"
                target.mkdir(parents=True)
                for name in ("rtc.cfg", "edge.cfg"):
                    (target / name).write_bytes((config / name).read_bytes())
                self.assertEqual(start.camera_devices(workspace, False),
                                 [f"/dev/video{i}" for i in range(6)])
                (target / "rtc.cfg").write_text(
                    '{"edge":{"stereo_camera":{"left_device":"/dev/video7","right_device":"/dev/video8"}}}')
                self.assertEqual(start.camera_devices(workspace, True), ["/dev/video7", "/dev/video8"])
                with self.assertRaises(KeyError):
                    start.camera_devices(workspace, False)

    @patch("start.Path.is_dir", return_value=False)
    @patch("start.Path.is_char_device", return_value=True)
    @patch("start.os.access", return_value=True)
    def test_device_nodes_permissions_and_full_mode_can(self, access, char_device, is_dir):
        start.check_devices(["/dev/video0"], True)
        is_dir.assert_not_called()
        with self.assertRaisesRegex(RuntimeError, "can0"):
            start.check_devices(["/dev/video0"], False)
        is_dir.return_value = True
        start.check_devices(["/dev/video0"], False)
        for missing in (char_device, access):
            missing.return_value = False
            with self.assertRaisesRegex(RuntimeError, "video0"):
                start.check_devices(["/dev/video0"], True)
            missing.return_value = True

    @patch.dict(os.environ, {})
    @patch("start.camera_devices", return_value=["/dev/video0"])
    @patch("start.subprocess.check_output")
    @patch("start.check_devices")
    @patch("start.configure_audio")
    @patch("start.os.execv")
    @patch("sys.stderr", new_callable=io.StringIO)
    def test_skipped_boot_exits_cleanly_without_retry(self, err, execute, audio, devices, output, config):
        with patch("sys.argv", ["start.py", "--boot"]):
            output.side_effect = subprocess.TimeoutExpired("systemctl", 5)
            start.main()
            output.side_effect = [SUCCESS, PermissionError("journalctl")]
            start.main()
            output.side_effect = [SUCCESS, log_line("video0 init failed or no camera !")]
            start.main()
            devices.assert_not_called()
            output.side_effect = [SUCCESS, log_line("video0 init succeed !")] * 3
            devices.side_effect = [RuntimeError("video0"), None, None, RuntimeError("removed")]
            start.main()
            audio.assert_not_called()
            audio.side_effect = [RuntimeError("AB13X"), (SINK, SOURCE)]
            start.main()
            self.assertEqual(audio.call_count, 1)
            start.main()
        execute.assert_not_called()
        self.assertEqual(err.getvalue().count("本次跳过自启"), 6)

    @patch.dict(os.environ, {})
    @patch("start.camera_devices", return_value=["/dev/video0"])
    @patch("start.subprocess.check_output")
    @patch("start.check_devices")
    @patch("start.configure_audio", return_value=(SINK, SOURCE))
    @patch("start.os.execv")
    def test_check_only_and_successful_boot(self, execute, audio, devices, output, config):
        output.side_effect = [SUCCESS, log_line("video0 init succeed !")] * 2
        with patch("sys.argv", ["start.py", "--check-devices", "--edge-only"]):
            start.main()
            execute.assert_not_called()
            devices.assert_called_once_with(["/dev/video0"], True)
            audio.assert_called_once()
            output.side_effect = ["LoadState=not-found"]
            with self.assertRaises(SystemExit):
                start.main()
        output.side_effect = [SUCCESS, log_line("video0 init succeed !")]
        with patch("sys.argv", ["start.py", "--boot"]):
            start.main()
        script = str(Path(start.__file__).resolve().parents[1] / "start_all.sh")
        execute.assert_called_once_with(script, [script])

    @patch("start.time.sleep")
    @patch("start.pactl")
    def test_missing_mic_after_profile_change_is_bounded(self, pactl, sleep):
        pactl.side_effect = [CARDS, ""] + [SINKS, MONITORS] * 10
        with self.assertRaisesRegex(RuntimeError, "麦克风"):
            start.configure_audio()
        self.assertEqual(sleep.call_count, 10)
        self.assertNotIn(call("set-default-sink", SINK), pactl.call_args_list)

    @patch("start.pactl")
    def test_speaker_preferred_over_headphones_when_both_available(self, pactl):
        ports = """    Ports:
        analog-output-headphones: Headphones (available)
        analog-output-speaker: Speakers (available)
    Active Port: analog-output-headphones
"""
        pactl.side_effect = [CARDS, "", SINKS + ports, SOURCES, "", "", "", INFO]
        start.configure_audio()
        pactl.assert_any_call("set-sink-port", SINK, "analog-output-speaker")

    @patch("start.time.sleep")
    @patch("start.pactl")
    def test_profile_change_and_late_source(self, pactl, sleep):
        pactl.side_effect = [CARDS, "", SINKS, MONITORS, SINKS, SOURCES, "", "", INFO]
        self.assertEqual(start.configure_audio(), (SINK, SOURCE))
        sleep.assert_called_once()
        pactl.assert_any_call("set-card-profile", "alsa_card." + CARD, DUPLEX)
        pactl.assert_has_calls([call("set-default-sink", SINK),
                                call("set-default-source", SOURCE), call("info")])

    @patch("start.pactl", return_value="Card #0\n    Name: alsa_card.platform-tegra\n")
    def test_no_unrelated_card(self, pactl):
        with self.assertRaises(RuntimeError):
            start.configure_audio()
        pactl.assert_called_once_with("list", "cards")

    @patch("start.pactl", return_value=MONITORS)
    def test_no_monitor_or_different_card(self, pactl):
        self.assertIsNone(start.endpoint("sources", CARD))

    @patch("start.pactl")
    def test_microphone_instead_of_line_in(self, pactl):
        ports = """    Ports:
        analog-input-front-mic: Front Microphone (not available)
        analog-input-mic: Microphone (available)
    Active Port: analog-input-linein
"""
        pactl.side_effect = [CARDS, "", SINKS, SOURCES + ports, "", "", "", INFO]
        start.configure_audio()
        pactl.assert_any_call("set-source-port", SOURCE, "analog-input-mic")

    @patch("start.pactl")
    def test_unavailable_microphone_does_not_select_line_in(self, pactl):
        ports = """    Ports:
        analog-input-mic: Microphone (not available)
    Active Port: analog-input-linein
"""
        with self.assertRaisesRegex(RuntimeError, "端口"):
            start.select_port("source", (SOURCE, ports), "analog-input-mic")
        pactl.assert_not_called()

    @patch("start.pactl")
    def test_prefers_available_analog_sink_port(self, pactl):
        ports = """    Ports:
        analog-output-headphones: Headphones (not available)
        analog-output-speaker: Speakers (available)
    Active Port: analog-output-headphones
"""
        pactl.side_effect = [CARDS, "", SINKS + ports, SOURCES, "", "", "", INFO]
        start.configure_audio()
        pactl.assert_any_call("set-sink-port", SINK, "analog-output-speaker")

    @patch("start.pactl")
    def test_unavailable_sink_port_does_not_select_silently(self, pactl):
        ports = """    Ports:
        analog-output-speaker: Speakers (not available)
    Active Port: analog-output-speaker
"""
        with self.assertRaisesRegex(RuntimeError, "端口"):
            start.select_port("sink", (SINK, ports), r"analog-output(?:-[\w-]+)?")
        pactl.assert_not_called()

    @patch("start.pactl")
    def test_verify_real_defaults(self, pactl):
        active = CARDS.replace("Active Profile: output:analog-stereo", f"Active Profile: {DUPLEX}")
        pactl.side_effect = [active, SINKS, SOURCES, "", "", INFO.replace(SINK, "HDMI")]
        with self.assertRaisesRegex(RuntimeError, "回读"):
            start.configure_audio()

    @patch.dict(os.environ, {"PULSE_SOURCE": "old"})
    @patch("start.configure_audio", return_value=(SINK, SOURCE))
    @patch("start.os.execv")
    def test_launch_modes(self, execute, configure):
        for mode in ([], ["--edge-only"], ["--audio-only"]):
            with patch("sys.argv", ["start.py", *mode]):
                execute.reset_mock()
                start.main()
                if mode == ["--audio-only"]:
                    execute.assert_not_called()
                    continue
                script = str(Path(start.__file__).resolve().parents[1] / "start_all.sh")
                args = ["--no-build", "--edge-only"] if mode else []
                execute.assert_called_once_with(script, [script, *args])
                self.assertEqual(os.environ["PULSE_SOURCE"], SOURCE)
                self.assertEqual(os.environ["PULSE_SINK"], SINK)
                self.assertEqual(os.environ["SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE"], "pulse")
                self.assertEqual(os.environ["SDL_AUDIO_ALSA_DEFAULT_RECORDING_DEVICE"], "pulse")


if __name__ == "__main__":
    unittest.main()
