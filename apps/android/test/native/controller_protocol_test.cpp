#include "controller_protocol.h"
#include <cassert>
#include <cmath>
#include <limits>

static void TestMouseFeedback() {
  using namespace crossdesk;
  for (int flag = MouseFlag::move; flag <= MouseFlag::wheel_horizontal; ++flag) {
    RemoteAction action{};
    action.type = mouse;
    action.m = {.25f, .75f, 0, static_cast<MouseFlag>(flag)};
    RemoteAction decoded{};
    assert(decoded.from_json(action.to_json()) && !decoded.cursor_feedback);
    action.cursor_feedback = true;
    assert(decoded.from_json(action.to_json()) && decoded.cursor_feedback);
    assert(decoded.m.flag == flag && !decoded.m.relative && decoded.m.x == .25f && decoded.m.y == .75f);
    auto relative = android_controller::RelativeMouseMessage(flag, -5, 7, 0);
    assert(decoded.from_json(relative) && decoded.m.relative && decoded.m.flag == flag);
    assert(!decoded.cursor_feedback && decoded.m.x == 0 && decoded.m.y == 0);
    assert(decoded.m.dx == (flag == MouseFlag::move ? -5 : 0) && decoded.m.dy == (flag == MouseFlag::move ? 7 : 0));
  }
  assert(android_controller::RelativeMouseMessage(-1, 0, 0, 0).empty());
  assert(android_controller::RelativeMouseMessage(0, std::numeric_limits<float>::infinity(), 0, 0).empty());
}

int main() {
  using namespace crossdesk;
  TestMouseFeedback();
  assert(mobile_controller::IsPlaybackStream("audio", 5));
  assert(mobile_controller::IsPlaybackStream(kAudioStream, sizeof(kAudioStream) - 1));
  assert(!mobile_controller::IsPlaybackStream(kMicrophoneStream, sizeof(kMicrophoneStream) - 1));
  assert(!mobile_controller::IsPlaybackStream("audio_extra", 11));
  assert(!mobile_controller::IsPlaybackStream(nullptr, 0));
  for (int bitrate : {-1, 0, 1, 20, 100, 101}) {
    const auto message = mobile_controller::VideoSubscriptionMessage(2, 144, 0, bitrate, false, UINT32_MAX);
    const bool valid = bitrate >= 0 && bitrate <= 100;
    assert(message.empty() != valid);
    if (!valid) continue;
    const auto subscription = PreviewSubscription::Parse(nlohmann::json::parse(message));
    assert(subscription && subscription->fps == 60 && subscription->frame_rate == 144);
    assert(!subscription->audio && subscription->max_bitrate_bps == bitrate * 1'000'000);
    assert(subscription->quality == 2 && subscription->preference == 0 && subscription->request_id == UINT32_MAX);
  }
  assert(mobile_controller::VideoSubscriptionMessage(2, 60, 0, 20, true, 0).empty());
  auto status = nlohmann::json{{"type", "deskhub_preview_status"}, {"version", 1}, {"request_id", 1}, {"accepted", true}};
  assert(mobile_controller::IsVideoSubscriptionStatus(status));
  for (auto id : {nlohmann::json(0), nlohmann::json(-1), nlohmann::json(1.0), nlohmann::json(uint64_t(UINT32_MAX) + 1)}) {
    auto bad = status; bad["request_id"] = id; assert(!mobile_controller::IsVideoSubscriptionStatus(bad));
  }
  status["accepted"] = "true"; assert(!mobile_controller::IsVideoSubscriptionStatus(status));
  for (int quality = -1; quality <= 5; ++quality)
    for (int rate : {0, 15, 24, 30, 60, 120, 144, 145})
      for (int preference = -1; preference <= 3; ++preference) {
        const auto message = android_controller::VideoSettingsMessage(quality, rate, preference, UINT32_MAX);
        const bool valid = quality >= 0 && quality <= 4 && preference >= 0 && preference <= 2 &&
                           (rate == 15 || rate == 30 || rate == 60 || rate == 120 || rate == 144);
        assert(message.empty() != valid);
        if (!valid) continue;
        // Decode the actual Android outgoing message with the desktop's wire parser.
        RemoteAction desktop{};
        assert(desktop.from_json(message) && desktop.type == video_settings);
        assert(desktop.vs.quality == quality && desktop.vs.frame_rate == rate && desktop.vs.preference == preference);
        assert(desktop.vs.request_id == UINT32_MAX && !desktop.vs.accepted);
        desktop.type = video_settings_status; desktop.vs.accepted = true;
        RemoteAction reply{}; assert(reply.from_json(desktop.to_json()));
        assert(reply.type == video_settings_status && reply.vs.accepted && reply.vs.request_id == UINT32_MAX);
      }
  MiniRtcNetTrafficStats stats{};
  stats.video_inbound_stats.bitrate = 8'000'000; stats.video_inbound_stats.loss_rate = .02f;
  stats.audio_inbound_stats.bitrate = 64'000; stats.audio_outbound_stats.bitrate = 128'000;
  stats.data_inbound_stats.bitrate = 2000; stats.data_outbound_stats.bitrate = 3000;
  stats.total_inbound_stats.bitrate = UINT32_MAX; stats.total_outbound_stats.bitrate = 131'000;
  stats.total_inbound_stats.loss_rate = 1.2f; stats.rtt_ms = 40; stats.srtp_active = true;
  auto json = android_controller::NetworkReport(stats, MiniRtcTraversalRelay);
  assert(json.at("mode") == 1 && json.at("srtp") == true && json.at("rtt") == 40);
  assert(json.at("video").at("inbound") == 8'000'000 && json.at("audio").at("outbound") == 128'000);
  assert(json.at("data").at("inbound") == 2000 && json.at("data").at("outbound") == 3000);
  assert(json.at("total").at("inbound").get<uint32_t>() == UINT32_MAX);
  assert(std::abs(json.at("total").at("loss").get<double>() - 1.2) < .001);
  stats.rtt_ms = -1; stats.srtp_active = false;
  json = android_controller::NetworkReport(stats, MiniRtcTraversalUnknown);
  assert(json.at("mode") == 2 && json.at("srtp") == false && json.at("rtt") == -1);
}
