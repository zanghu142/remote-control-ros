#include "rtc_console_options.h"
#include "device_slot_registry.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void Check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << std::endl;
    std::exit(1);
  }
}

rtc_console::AppOptions Parse(const std::vector<std::string>& arguments) {
  std::vector<char*> argv;
  for (const std::string& argument : arguments) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  return rtc_console::ParseOptions(static_cast<int>(argv.size()), argv.data());
}

void WriteConfig(const std::string& path, const std::string& content) {
  std::ofstream output(path);
  Check(output.is_open(), "open temporary config");
  output << content;
  Check(static_cast<bool>(output), "write temporary config");
}

void TestDefaults() {
  const rtc_console::AppOptions options = Parse({"rtc_console"});
  Check(!options.no_render, "render by default");
  Check(options.room_id == "zhejianglab", "default room");
}

void TestNoRenderAndRoom() {
  const rtc_console::AppOptions options =
      Parse({"rtc_console", "--no-render", "--room", "test-room"});
  Check(options.no_render, "enable no-render mode");
  Check(options.room_id_from_command_line,
        "mark command-line room override");
  Check(options.room_id == "test-room", "parse room");

  const rtc_console::AppOptions alias =
      Parse({"rtc_console", "--headless"});
  Check(alias.no_render, "accept headless alias");

  const auto configured = Parse({"rtc_console", "--config", "/tmp/console/rtc.cfg"});
  Check(configured.config_path == "/tmp/console/rtc.cfg", "parse explicit config path");
  for (const auto& arguments : {std::vector<std::string>{"rtc_console", "--config"},
                               std::vector<std::string>{"rtc_console", "--config", ""}}) {
    bool rejected = false;
    try { Parse(arguments); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected, "reject missing or empty config path");
  }
}

void TestConfig() {
  const std::string path = "rtc_console_options_test_config.json";

  WriteConfig(path,
              "{\"console\":{\"room\":\"configured-room\","
              "\"auto_open_room\":true}}");
  const rtc_console::AppConfig enabled_config = rtc_console::LoadConfig(path);
  Check(enabled_config.room_id == "configured-room",
        "load configured room");
  Check(enabled_config.auto_open_room,
        "load enabled room auto-open");

  WriteConfig(path,
              "{\"console\":{\"room\":\"other-room\","
              "\"auto_open_room\":false}}");
  const rtc_console::AppConfig disabled_config = rtc_console::LoadConfig(path);
  Check(disabled_config.room_id == "other-room",
        "load second configured room");
  Check(!disabled_config.auto_open_room,
        "load disabled room auto-open");

  WriteConfig(path, "{}");
  const rtc_console::AppConfig default_config = rtc_console::LoadConfig(path);
  Check(default_config.room_id == "zhejianglab", "default configured room");
  Check(!default_config.auto_open_room,
        "default room auto-open to disabled");
    Check(default_config.steering_wheel_range_deg == 900.0 &&
      !default_config.steering_servo_calibrated, "default steering is uncalibrated");
  Check(default_config.stereo_fisheye_strength == 1.0 &&
        default_config.surround_fisheye_strengths.at("front") == 1.0 &&
        default_config.surround_fisheye_strengths.at("rear") == 1.0 &&
        default_config.surround_fisheye_strengths.at("left") == 1.0 &&
        default_config.surround_fisheye_strengths.at("right") == 1.0,
        "default fisheye strength is fully corrected");
  WriteConfig(path,
              "{\"console\":{\"stereo_fisheye\":{\"enabled\":true,"
              "\"calibration_file\":\"a.yml\",\"strength\":0.5},"
              "\"surround_fisheye\":{\"enabled\":true,\"calibration_files\":{"
              "\"front\":\"f\",\"rear\":\"r\",\"left\":\"l\",\"right\":\"rt\"},"
              "\"strengths\":{\"front\":0.6,\"rear\":0.5,\"left\":0.4,\"right\":0.3}}}}");
  const auto partial_fisheye = rtc_console::LoadConfig(path);
  Check(partial_fisheye.stereo_fisheye_strength == 0.5 &&
        partial_fisheye.surround_fisheye_strengths.at("front") == 0.6 &&
        partial_fisheye.surround_fisheye_strengths.at("rear") == 0.5 &&
        partial_fisheye.surround_fisheye_strengths.at("left") == 0.4 &&
        partial_fisheye.surround_fisheye_strengths.at("right") == 0.3,
        "load partial fisheye strength per surround camera");
  WriteConfig(path,
              "{\"console\":{\"surround_fisheye\":{\"enabled\":true,\"calibration_files\":{"
              "\"front\":\"f\",\"rear\":\"r\",\"left\":\"l\",\"right\":\"rt\"},"
              "\"strength\":0.7,\"strengths\":{\"front\":0.5}}}}");
  const auto legacy_fisheye = rtc_console::LoadConfig(path);
  Check(legacy_fisheye.surround_fisheye_strengths.at("front") == 0.5 &&
        legacy_fisheye.surround_fisheye_strengths.at("rear") == 0.7 &&
        legacy_fisheye.surround_fisheye_strengths.at("left") == 0.7 &&
        legacy_fisheye.surround_fisheye_strengths.at("right") == 0.7,
        "legacy surround strength applies as per-camera default");
  for (const auto& strength : {"-0.1", "1.1", "\"0.5\"", "null"}) {
    for (const auto& section : {
      std::string("{\"stereo_fisheye\":{\"enabled\":true,\"calibration_file\":\"a.yml\",\"strength\":") +
          strength + "}}",
      std::string("{\"surround_fisheye\":{\"enabled\":true,\"calibration_files\":{\"front\":\"f\",\"rear\":\"r\",\"left\":\"l\",\"right\":\"rt\"},\"strength\":") +
          strength + "}}",
      std::string("{\"surround_fisheye\":{\"enabled\":true,\"calibration_files\":{\"front\":\"f\",\"rear\":\"r\",\"left\":\"l\",\"right\":\"rt\"},\"strengths\":{\"front\":") +
          strength + "}}}"}) {
      WriteConfig(path, std::string("{\"console\":") + section + "}");
      bool rejected = false;
      try { rtc_console::LoadConfig(path); }
      catch (const std::runtime_error&) { rejected = true; }
      Check(rejected, "reject invalid fisheye strength");
    }
  }
  WriteConfig(path,
              "{\"console\":{\"surround_fisheye\":{\"enabled\":true,\"calibration_files\":{"
              "\"front\":\"f\",\"rear\":\"r\",\"left\":\"l\",\"right\":\"rt\"},"
              "\"strengths\":{\"top\":0.5}}}}");
  bool unknown_strength_camera_rejected = false;
  try { rtc_console::LoadConfig(path); }
  catch (const std::runtime_error&) { unknown_strength_camera_rejected = true; }
  Check(unknown_strength_camera_rejected, "reject unknown surround strength camera");
    for (const auto& limits : {"\"left_deg\":60,\"right_deg\":120",
               "\"left_deg\":120,\"right_deg\":60"}) {
      WriteConfig(path, std::string("{\"console\":{\"steering\":{\"wheel_range_deg\":1080,") +
      "\"servo\":{\"center_deg\":90," + limits + "}}}}");
      const auto calibrated = rtc_console::LoadConfig(path);
      Check(calibrated.steering_wheel_range_deg == 1080.0 &&
        calibrated.steering_servo_calibrated &&
        calibrated.steering_servo_center_deg == 90.0 &&
        calibrated.steering_servo_left_deg + calibrated.steering_servo_right_deg == 180.0,
        "load steering calibration including reversed installation");
    }
    for (const auto& steering : {"[]", "{\"wheel_range_deg\":0}",
    "{\"wheel_range_deg\":-900}", "{\"wheel_range_deg\":\"900\"}",
    "{\"servo\":null}", "{\"servo\":{\"center_deg\":90}}",
    "{\"servo\":{\"left_deg\":90,\"center_deg\":90,\"right_deg\":120}}",
    "{\"servo\":{\"left_deg\":60,\"center_deg\":130,\"right_deg\":120}}"}) {
      WriteConfig(path, std::string("{\"console\":{\"steering\":") + steering + "}}");
      bool rejected = false;
      try { rtc_console::LoadConfig(path); }
      catch (const std::runtime_error&) { rejected = true; }
      Check(rejected, "reject invalid steering calibration");
    }

  WriteConfig(path, "{\"console\":{\"room\":1}}");
  bool invalid_room_rejected = false;
  try {
    rtc_console::LoadConfig(path);
  } catch (const std::runtime_error& ex) {
    invalid_room_rejected =
        std::string(ex.what()).find("console.room") != std::string::npos;
  }
  Check(invalid_room_rejected, "reject invalid configured room");

  WriteConfig(path, "{\"console\":{\"auto_open_room\":1}}");
  bool invalid_type_rejected = false;
  try {
    rtc_console::LoadConfig(path);
  } catch (const std::runtime_error& ex) {
    invalid_type_rejected =
        std::string(ex.what()).find("console.auto_open_room") !=
        std::string::npos;
  }
  Check(invalid_type_rejected, "reject non-boolean room auto-open");
  std::remove(path.c_str());
}

void TestHelp() {
  const rtc_console::AppOptions options = Parse({"rtc_console", "--help"});
  Check(options.show_help, "parse help");
}

void TestKeyBindings() {
  const std::string path = "rtc_console_keys_test.json";
  WriteConfig(path, "{}");
  const auto defaults = rtc_console::LoadConfig(path);
  Check(defaults.key_bindings.at("forward") == std::vector<std::string>{"UpArrow"},
    "preserve default driving keys");
  Check(defaults.key_bindings.size() == 22, "cover all application keyboard actions");
  WriteConfig(path, "{\"console\":{\"key_bindings\":{\"forward\":[\"W\",\"F1\"],\"takeover\":\"T\"}}}");
  const auto changed = rtc_console::LoadConfig(path);
  Check(changed.key_bindings.at("forward") == std::vector<std::string>({"W", "F1"}) &&
    changed.key_bindings.at("takeover")[0] == "T" &&
    changed.key_bindings.at("brake_takeover")[0] == "B",
    "override selected actions and keep omitted defaults");
  for (const auto& bindings : {"[]", "{\"unknown\":\"W\"}",
   "{\"forward\":\"w\"}", "{\"forward\":\"Ctrl+W\"}",
   "{\"forward\":[]}", "{\"forward\":[1]}", "{\"forward\":null}",
   "{\"forward\":\"B\"}", "{\"forward\":[\"W\",\"W\"]}"}) {
    WriteConfig(path, std::string("{\"console\":{\"key_bindings\":") + bindings + "}}");
    bool rejected = false;
    try { rtc_console::LoadConfig(path); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected, "reject invalid or conflicting keyboard bindings");
  }
  std::remove(path.c_str());
}

void TestExternalConfig() {
  const std::string path = "rtc_console_external_main.json";
  const std::string external = "rtc_console_external.json";
  WriteConfig(external, "{\"room\":\"external-room\",\"key_bindings\":{\"takeover\":\"T\"}}");
  WriteConfig(path, "{\"console\":{\"config\":\"rtc_console_external.json\"},\"edge\":{\"config\":\"missing.json\"}}");
  const auto loaded = rtc_console::LoadConfig("./" + path);
  Check(loaded.room_id == "external-room" && loaded.key_bindings.at("takeover")[0] == "T",
        "load relative external config without loading other role");
  for (const auto& reference : {"{\"config\":\"missing.json\"}",
       "{\"config\":\"\"}", "{\"config\":1}",
       "{\"config\":\"rtc_console_external.json\",\"room\":\"inline\"}"}) {
    WriteConfig(path, std::string("{\"console\":") + reference + "}");
    bool rejected = false;
    try { rtc_console::LoadConfig(path); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected, "reject missing, invalid or mixed external config");
  }
  WriteConfig(path, "{\"console\":{\"config\":\"rtc_console_external.json\"}}");
  for (const auto& content : {"[]", "{", "{\"config\":\"nested.json\"}"}) {
    WriteConfig(external, content);
    bool rejected = false;
    try { rtc_console::LoadConfig(path); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected, "reject invalid or nested external file");
  }
  std::remove(path.c_str());
  std::remove(external.c_str());
}

void TestDeviceSlots() {
  const std::string path = "rtc_console_slots_test.json";
  WriteConfig(path, "{\"console\":{\"device_slots\":[\"car_2\",\"car_1\",\"\",\"car_4\"]}}");
  const auto config = rtc_console::LoadConfig(path);
  rtc_console::DeviceSlotRegistry registry;
  registry.Configure(config.device_slots);
  registry.Identify(20, "car_1");
  registry.Identify(10, "car_2");
  registry.Identify(30, "unbound");
  auto slots = registry.Snapshot();
  Check(slots[0].session_id == 10 && slots[1].session_id == 20,
    "arrival order does not change bindings");
  Check(slots[2].session_id == 0 && slots[3].session_id == 0,
    "unbound peers do not occupy empty slots");
  registry.Disconnect(10);
  Check(registry.Snapshot()[0].session_id == 0 &&
    registry.Snapshot()[1].session_id == 20, "offline slot does not compact");
  registry.Identify(40, "car_2");
  registry.Disconnect(10);
  Check(registry.Snapshot()[0].session_id == 40, "reconnect retains slot");
  registry.Identify(50, "car_2");
  Check(registry.Snapshot()[0].conflict &&
    registry.Snapshot()[0].session_id == 0, "duplicate identity blocks slot");
  registry.Disconnect(50);
  Check(registry.Snapshot()[0].session_id == 40, "conflict clears on disconnect");
  registry.Clear();
  Check(registry.Snapshot()[0].session_id == 0 &&
    registry.Snapshot()[0].device_id == "car_2", "reset preserves bindings");
  for (const auto& content : {
  "{\"console\":{\"device_slots\":[\"car_1\"]}}",
  "{\"console\":{\"device_slots\":[\"car_1\",\"car_1\",\"\",\"\"]}}",
  "{\"console\":{\"device_slots\":[1,\"\",\"\",\"\"]}}",
  "{\"console\":{\"device_slots\":[\"car 1\",\"\",\"\",\"\"]}}"}) {
    WriteConfig(path, content);
    bool rejected = false;
    try { rtc_console::LoadConfig(path); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected, "reject invalid slot configuration");
  }
  std::remove(path.c_str());
}

void TestSaveConfig() {
  const std::string path = "rtc_console_save_test.json";
  const std::string external = "rtc_console_save_external.json";
  WriteConfig(path, "{\"api_server\":\"old:9090\",\"edge\":{\"config\":\"missing.json\"},\"console\":{\"custom\":17}}");
  auto config = rtc_console::LoadConfig(path);
  config.room_id = "saved-room";
  config.auto_open_room = true;
  config.steering_servo_calibrated = true;
  config.steering_servo_left_deg = 60;
  config.steering_servo_center_deg = 90;
  config.steering_servo_right_deg = 120;
  config.key_bindings["takeover"] = {"T", "F1"};
  config.stereo_fisheye_strength = 0.6;
  config.surround_fisheye_strengths["front"] = 0.4;
  config.surround_fisheye_strengths["rear"] = 0.5;
  config.surround_fisheye_strengths["left"] = 0.6;
  config.surround_fisheye_strengths["right"] = 0.7;
  config.rtc_settings["api_server"] = "new:9090";
  rtc_console::SaveConfig(path, config);
  const auto saved = rtc_console::LoadConfig(path);
  Check(saved.room_id == "saved-room" && saved.auto_open_room &&
    saved.key_bindings.at("takeover").size() == 2 &&
    saved.steering_servo_calibrated &&
    saved.stereo_fisheye_strength == 0.6 &&
    saved.surround_fisheye_strengths.at("front") == 0.4 &&
    saved.surround_fisheye_strengths.at("rear") == 0.5 &&
    saved.surround_fisheye_strengths.at("left") == 0.6 &&
    saved.surround_fisheye_strengths.at("right") == 0.7,
    "round trip all console settings");
  nlohmann::json root;
  { std::ifstream input(path); input >> root; }
  Check(root["console"]["custom"] == 17 && root["edge"]["config"] == "missing.json" &&
    root["api_server"] == "new:9090" &&
    root["console"]["stereo_fisheye"]["strength"] == 0.6 &&
    root["console"]["surround_fisheye"]["strengths"]["front"] == 0.4 &&
    root["console"]["surround_fisheye"]["strengths"]["rear"] == 0.5 &&
    root["console"]["surround_fisheye"]["strengths"]["left"] == 0.6 &&
    root["console"]["surround_fisheye"]["strengths"]["right"] == 0.7,
    "preserve unrelated fields and save RTC settings");
  config.room_id.clear();
  bool rejected = false;
  try { rtc_console::SaveConfig(path, config); }
  catch (const std::exception&) { rejected = true; }
  Check(rejected && rtc_console::LoadConfig(path).room_id == "saved-room",
    "invalid settings do not overwrite file");
    config.room_id = "saved-room";
    config.rtc_settings["api_server"] = "";
    rejected = false;
    try { rtc_console::SaveConfig(path, config); }
    catch (const std::exception&) { rejected = true; }
    Check(rejected && rtc_console::LoadConfig(path).rtc_settings.at("api_server") == "new:9090",
      "reject empty server without overwriting settings");
  WriteConfig(external, "{\"custom\":42}");
  WriteConfig(path, "{\"console\":{\"config\":\"rtc_console_save_external.json\"},\"api_server\":\"old\"}");
  config = rtc_console::LoadConfig(path);
  config.room_id = "external-saved";
  config.rtc_settings["api_server"] = "new";
  rtc_console::SaveConfig("./" + path, config);
  { std::ifstream input(path); input >> root; }
  Check(root["console"]["config"] == external && root["api_server"] == "new",
    "external save preserves reference and updates shared settings");
  Check(rtc_console::LoadConfig(path).room_id == "external-saved",
    "external settings round trip");
  { std::ifstream input(external); input >> root; }
  Check(root["custom"] == 42 && !root.contains("console"), "preserve external root fields");
  std::remove(path.c_str());
  std::remove(external.c_str());
}

void TestInvalidArguments() {
  bool missing_room_rejected = false;
  try {
    Parse({"rtc_console", "--room"});
  } catch (const std::runtime_error&) {
    missing_room_rejected = true;
  }
  Check(missing_room_rejected, "reject missing room");

  bool unknown_rejected = false;
  try {
    Parse({"rtc_console", "--unknown"});
  } catch (const std::runtime_error&) {
    unknown_rejected = true;
  }
  Check(unknown_rejected, "reject unknown argument");
}

}

int main(int argc, char** argv) {
  Check(argc <= 2, "accept at most one deployment config path");
  if (argc == 2) {
    const auto config = rtc_console::LoadConfig(argv[1]);
#if defined(_WIN32)
    Check(config.rtc_settings.value("use_NVDEC", false), "deployed Windows config enables NVDEC");
#endif
    Check(config.room_id == "test1", "load deployed external console config");
    Check(!config.auto_open_room, "deployed config does not automatically open a room");
    Check(!config.steering_servo_calibrated, "deployed config has no assumed servo calibration");
    Check(config.device_slots == std::array<std::string, 4>{"car_1", "car_2", "car_3", "car_4"},
          "load deployed device slots");
    std::cout << "rtc_console deployment config tests passed" << std::endl;
    return 0;
  }
  TestDefaults();
  TestNoRenderAndRoom();
  TestHelp();
  TestInvalidArguments();
  TestConfig();
  TestKeyBindings();
  TestExternalConfig();
  TestDeviceSlots();
  TestSaveConfig();
  std::cout << "rtc_console options tests passed" << std::endl;
  return 0;
}
