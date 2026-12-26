"""Run with python3 -m unittest discover -s jetson_autostart."""

import os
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


class BootTests(unittest.TestCase):
    @patch("start.time.sleep")
    @patch("start.subprocess.run")
    def test_waits_for_vendor_camera_init_service(self, run, sleep):
        run.side_effect = [
            type("Result", (), {"returncode": 0, "stdout": "LoadState=loaded\nActiveState=active\n"
                                          "ExecMainStatus=\n"
                                          "ExecMainExitTimestampMonotonic=\n"})(),
            type("Result", (), {"returncode": 0, "stdout": "LoadState=loaded\nActiveState=inactive\n"
                                          "ExecMainStatus=0\n"
                                          "ExecMainExitTimestampMonotonic=123\n"})(),
        ]
        start.wait_for_camera_init()
        self.assertEqual(run.call_count, 2)
        sleep.assert_called_once_with(1)

    @patch("start.subprocess.run")
    def test_skips_missing_vendor_camera_init_service(self, run):
        run.return_value = type(
            "Result", (), {"returncode": 0, "stdout": "LoadState=not-found\n"}
        )()
        start.wait_for_camera_init()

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

    @patch("start.time.sleep")
    @patch("start.os.access", side_effect=[False, True])
    def test_late_camera(self, access, sleep):
        start.wait_for_cameras(["/dev/video7"])
        sleep.assert_called_once_with(1)

    @patch.dict(os.environ, {})
    @patch("start.camera_devices", return_value=["/dev/video7"])
    @patch("start.configure_audio", return_value=(SINK, SOURCE))
    @patch("start.os.access", return_value=False)
    @patch("start.time.sleep")
    @patch("start.os.execv")
    def test_camera_timeout_prevents_launch(self, execute, sleep, access, configure, devices):
        with patch("sys.argv", ["start.py", "--boot", "--edge-only"]):
            with self.assertRaisesRegex(SystemExit, "/dev/video7"):
                start.main()
        self.assertEqual(sleep.call_count, 30)
        execute.assert_not_called()

    @patch("start.time.sleep")
    @patch("start.configure_audio")
    def test_service_waits_without_launching_for_missing_audio(self, configure, sleep):
        configure.side_effect = [RuntimeError("USB 尚未就绪"), (SINK, SOURCE)]
        self.assertEqual(start.wait_for_audio(True), (SINK, SOURCE))
        sleep.assert_called_once_with(10)

    @patch("start.time.sleep")
    @patch("start.configure_audio", side_effect=RuntimeError("USB 尚未就绪"))
    def test_preflight_reports_missing_audio_without_retry(self, configure, sleep):
        with self.assertRaisesRegex(SystemExit, "USB"):
            start.wait_for_audio(False)
        sleep.assert_not_called()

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
                self.assertEqual(execute.call_args.args[1][2:], ["--no-build", "--headless", *mode])
                self.assertEqual(os.environ["PULSE_SOURCE"], SOURCE)
                self.assertEqual(os.environ["PULSE_SINK"], SINK)
                self.assertEqual(os.environ["SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE"], "pulse")
                self.assertEqual(os.environ["SDL_AUDIO_ALSA_DEFAULT_RECORDING_DEVICE"], "pulse")


if __name__ == "__main__":
    unittest.main()
