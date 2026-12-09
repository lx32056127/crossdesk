#pragma once

#include <array>
#include <nlohmann/json.hpp>
#include "remote_action.h"

namespace crossdesk {

// Local preferences only; the wire remains the negotiated VideoSettings
// message. Keep Balanced available alongside the two dedicated modes.
struct VideoProfiles {
  int selected = 1;
  std::array<VideoSettings, 3> settings{{{2, 60, 0, 0, false},
                                      {2, 60, 1, 0, false},
                                      {2, 60, 2, 0, false}}};
  // Per-mode sustained video budget; 0 lets congestion control choose. Keep
  // within the existing negotiated MiniRTC bandwidth extension's 100 Mbps.
  std::array<int, 3> bitrate_mbps{};
  bool RememberBitrate(int mode, int mbps) {
    if (mode < 0 || mode >= int(settings.size()) || mbps < 0 || mbps > 100) return false;
    bitrate_mbps[mode] = mbps;
    return true;
  }
  VideoSettings Current() const { return settings[selected]; }
  bool Remember(VideoSettings value) {
    if (!ValidVideoSettings(value)) return false;
    selected = value.preference;
    value.request_id = 0; value.accepted = false;
    value.color_settings = value.hdr_settings = false; // Renegotiate with every peer.
    settings[selected] = value;
    return true;
  }
  nlohmann::json Json() const {
    auto modes = nlohmann::json::array();
    for (size_t i = 0; i < settings.size(); ++i)
      modes.push_back({{"quality", settings[i].quality}, {"fps", settings[i].frame_rate},
                       {"bitrate_mbps", bitrate_mbps[i]}, {"full_chroma", settings[i].full_chroma}, {"hdr_video", settings[i].hdr_video}});
    return {{"selected", selected}, {"modes", modes}};
  }
  static VideoProfiles Read(const nlohmann::json& value) {
    VideoProfiles result;
    if (!value.is_object()) return result;
    if (value.contains("selected") && value["selected"].is_number_integer() &&
        value["selected"] >= 0 && value["selected"] <= 2)
      result.selected = value["selected"].get<int>();
    if (!value.contains("modes") || !value["modes"].is_array()) return result;
    const auto& modes = value["modes"];
    for (size_t i = 0; i < result.settings.size() && i < modes.size(); ++i) {
      const auto& mode = modes[i];
      if (!mode.is_object()) continue;
      if (mode.contains("full_chroma") && mode["full_chroma"].is_boolean())
        result.settings[i].full_chroma = mode["full_chroma"].get<bool>();
      if (mode.contains("hdr_video") && mode["hdr_video"].is_boolean())
        result.settings[i].hdr_video = mode["hdr_video"].get<bool>();
      if (result.settings[i].full_chroma && result.settings[i].hdr_video)
        result.settings[i].full_chroma = result.settings[i].hdr_video = false;
      if (mode.contains("quality") && mode["quality"].is_number_integer() &&
          mode["quality"] >= kVideoQualityLow && mode["quality"] <= kVideoQualityOriginal)
        result.settings[i].quality = mode["quality"].get<int>();
      if (mode.contains("fps") && mode["fps"].is_number_integer())
        for (int fps : kVideoFrameRates)
          if (mode["fps"] == fps) result.settings[i].frame_rate = fps;
      if (mode.contains("bitrate_mbps") && mode["bitrate_mbps"].is_number_integer() &&
          mode["bitrate_mbps"] >= 0 && mode["bitrate_mbps"] <= 100)
        result.bitrate_mbps[i] = mode["bitrate_mbps"].get<int>();
    }
    return result;
  }
};

}  // namespace crossdesk
