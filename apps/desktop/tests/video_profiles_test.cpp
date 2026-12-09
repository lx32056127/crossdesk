#include "video_profiles.h"
#include "video_latency_budget.h"
#include "preview_subscription.h"

#include <iostream>
#include <stdexcept>

namespace {
void Check(bool passed, const char* reason) {
  if (!passed) throw std::runtime_error(reason);
}
}

int main() {
  try {
    crossdesk::VideoProfiles profiles;
    Check(profiles.Current().preference == 1, "new device office default");
    Check(profiles.Remember({1, 144, 0, 77, true}), "save game profile");
    profiles.bitrate_mbps[0] = 15;
    profiles.bitrate_mbps[1] = 50;
    Check(profiles.Remember({2, 30, 1, 78, true}), "save office profile");
    profiles = crossdesk::VideoProfiles::Read(profiles.Json());
    Check(profiles.Current().frame_rate == 30 && profiles.Current().quality == 2, "office round trip");
    Check(profiles.settings[0].frame_rate == 144 && profiles.settings[0].quality == 1, "game overwritten by office");
    Check(profiles.settings[0].request_id == 0 && !profiles.settings[0].accepted, "stale acknowledgement persisted");
    Check(profiles.bitrate_mbps == std::array<int, 3>{15, 50, 0}, "mode bitrate ceilings not preserved independently");
    for (const auto& invalid : {nlohmann::json(-1), nlohmann::json(101), nlohmann::json(1.5),
                               nlohmann::json("50"), nlohmann::json(UINT64_MAX)}) {
      auto stored = profiles.Json(); stored["modes"][0]["bitrate_mbps"] = invalid;
      Check(crossdesk::VideoProfiles::Read(stored).bitrate_mbps[0] == 0, "invalid stored bitrate accepted");
    }
    auto legacy = profiles.Json(); legacy["modes"][0].erase("bitrate_mbps");
    Check(crossdesk::VideoProfiles::Read(legacy).bitrate_mbps[0] == 0, "legacy profile must retain automatic bitrate");
    auto demand = crossdesk::PreviewSubscription::Interactive(2, 144, 0);
    demand.request_id = 1;
    demand.max_bitrate_bps = 0; demand.LimitBitrate(15'000'000);
    Check(crossdesk::PreviewSubscription::Parse(demand.ToJson())->max_bitrate_bps == 15'000'000,
          "interactive user ceiling lost on wire");
    demand.max_bitrate_bps = 8'000'000; demand.LimitBitrate(15'000'000);
    Check(demand.max_bitrate_bps == 8'000'000, "user ceiling overrides smaller wall allocation");
    demand.max_bitrate_bps = 30'000'000; demand.LimitBitrate(15'000'000);
    Check(demand.max_bitrate_bps == 15'000'000, "wall allocation overrides smaller user ceiling");
    demand.LimitBitrate(0);
    Check(demand.max_bitrate_bps == 15'000'000, "automatic mode must preserve wall budget");
    demand.fps = 0; demand.max_bitrate_bps = 0; demand.LimitBitrate(15'000'000);
    Check(demand.fps == 0, "user limit must not resume a paused stream");
    Check(!profiles.Remember({5, 60, 0, 0, false}) && profiles.selected == 1, "invalid settings persisted");
    for (int quality : {crossdesk::kVideoQualityUltraLow, crossdesk::kVideoQualityOriginal}) {
      const crossdesk::VideoSettings settings{quality, 15, 1, 1, true};
      Check(profiles.Remember(settings), "extended video profile rejected");
      const auto saved = crossdesk::VideoProfiles::Read(profiles.Json()).Current();
      Check(saved.quality == quality && saved.frame_rate == 15, "extended profile lost");
      const auto fallback = crossdesk::VideoSettingsForPeer(saved, false, true);
      const int legacy_quality = quality == crossdesk::kVideoQualityUltraLow
          ? crossdesk::kVideoQualityLow : crossdesk::kVideoQualityHigh;
      Check(fallback.quality == legacy_quality && fallback.frame_rate == 30,
            "legacy peer would receive unsupported values");
      auto preview = crossdesk::PreviewSubscription::Interactive(quality, 15, 1);
      preview.request_id = 2;
      const auto parsed = crossdesk::PreviewSubscription::Parse(preview.ToJson());
      Check(parsed && parsed->quality == quality && parsed->frame_rate == 15,
            "preview discarded extended settings");
    }
    profiles = crossdesk::VideoProfiles::Read(nlohmann::json::parse(
        R"({"selected":999999999999,"modes":[{"quality":4294967296,"fps":4294967356},null,[]]})"));
    Check(profiles.selected == 1 && profiles.settings[0].quality == 2 && profiles.settings[0].frame_rate == 60,
          "corrupt stored profile not bounded");
    using Budget = minirtc::VideoLatencyBudget;
    using Content = MiniRtcVideoContentType;
    using Preference = MiniRtcVideoDegradationPreference;
    for (int fps : {30, 60, 120, 144}) {
      const auto game = Budget::For(Content::ScreenContent, Preference::MaintainFrameRate, fps);
      Check(game.admission_ms <= 34 && game.oldest_packet_ms == 2 * game.admission_ms, "gaming queue budget");
      Check(!game.EncodeExpired(game.encode_queue_ms - 1) && game.EncodeExpired(game.encode_queue_ms), "encode deadline boundary");
      for (auto preference : {Preference::MaintainResolution, Preference::Balanced}) {
        const auto office = Budget::For(Content::ScreenContent, preference, fps);
        Check(office.admission_ms == 80 && office.oldest_packet_ms == 100 && !office.EncodeExpired(10000), "office behavior changed");
      }
    }
    Check(Budget::For(Content::ScreenContent, Preference::MaintainFrameRate, 60).admission_ms == 17, "60fps budget");
    Check(Budget::For(Content::ScreenContent, Preference::MaintainFrameRate, 144).admission_ms == 8, "144fps budget");
    std::cout << "independent video profiles, corrupt storage and gaming deadlines passed\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
