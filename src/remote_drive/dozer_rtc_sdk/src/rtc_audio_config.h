#pragma once

#include <nlohmann/json.hpp>
#include "rtc_types.h"
#include "log/log_manager.h"

namespace vts_rtc {

inline bool ParseAudioNetworkConfig(const nlohmann::json& audio,
                                    AudioNetworkConfig* config) {
  if (!audio.is_object() || !config) return false;
  for (const char* section : {"codec", "jitter_buffer"}) {
    if (!audio.contains(section)) continue;
    const auto& settings = audio[section];
    if (!settings.is_object()) {
      LOG_ERROR("audio.%s must be an object", section);
      return false;
    }
    const bool codec = std::string(section) == "codec";
    for (auto it = settings.begin(); it != settings.end(); ++it) {
      const auto& key = it.key();
      const auto& value = it.value();
      const auto integer = [&](int minimum, int maximum) {
        return value.is_number_integer() && value >= minimum && value <= maximum;
      };
      if (codec && key == "audio_network_adaptor" && value.is_boolean()) {
        config->network_adaptor = value.get<bool>() ? 1 : 0;
      } else if (codec && key == "max_bitrate_bps" && integer(6000, 510000)) {
        config->max_bitrate_bps = value.get<int>();
      } else if (!codec && key == "audio_jitter_buffer_min_delay_ms" &&
                 integer(0, 10000)) {
        config->min_delay_ms = value.get<int>();
      } else if (!codec && key == "audio_jitter_buffer_max_packets" &&
                 integer(20, 2000)) {
        config->max_packets = value.get<int>();
      } else {
        LOG_ERROR("Invalid or unsupported audio.%s.%s", section, key.c_str());
        return false;
      }
    }
  }
  return true;
}

}  // namespace vts_rtc
