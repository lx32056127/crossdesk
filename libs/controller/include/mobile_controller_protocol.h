/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_CONTROLLER_PROTOCOL_H_
#define _MOBILE_CONTROLLER_PROTOCOL_H_

#include <minirtc.h>
#include <nlohmann/json.hpp>
#include <remote_action.h>
#include <preview_subscription.h>
#include <stream_names.h>
#include <string_view>
#include <cstring>
#include <cmath>

namespace crossdesk::mobile_controller {
// MiniRTC reports the sender's stream name. Desktop hosts publish "audio".
inline bool IsPlaybackStream(const char* name, size_t size) {
  if (!name) return false;
  const std::string_view stream(name, size);
  return stream == kAudioStream || stream == "audio";
}
inline std::string PrivacyMessage(int flag, bool block_local_input) {
  if (flag < 0 || flag > 3) return {};
  RemoteAction action{};
  action.type = privacy_command;
  action.pc = {static_cast<PrivacyCommandFlag>(flag), block_local_input};
  return action.to_json();
}
inline std::string SecureAttentionMessage() {
  RemoteAction action{};
  action.type = service_command;
  action.c.flag = send_sas;
  return action.to_json();
}
// A position-free pointer packet. (dx, dy) are host display pixels and only
// travel with MouseFlag::move. Returns empty for values the host would reject.
inline std::string RelativeMouseMessage(int flag, float dx, float dy, int wheel) {
  if (flag < 0 || flag > static_cast<int>(MouseFlag::wheel_horizontal) ||
      !std::isfinite(dx) || !std::isfinite(dy)) return {};
  RemoteAction action{};
  action.type = mouse;
  action.m = {0.f, 0.f, wheel, static_cast<MouseFlag>(flag)};
  action.m.relative = true;
  if (action.m.flag == MouseFlag::move) {
    action.m.dx = dx;
    action.m.dy = dy;
  }
  return action.to_json();
}
inline std::string VideoSettingsMessage(int quality, int frame_rate, int preference,
                                        uint32_t request_id) {
  RemoteAction action{};
  action.type = video_settings;
  action.vs = {quality, frame_rate, preference, request_id, false};
  return action.to_json();
}

// Interactive video plus a negotiated per-peer ceiling. Use the same request
// protocol as desktop so changing the ceiling does not affect other viewers.
inline std::string VideoSubscriptionMessage(int quality, int frame_rate, int preference,
                                            int bitrate_mbps, bool audio, uint32_t request_id) {
  if (!request_id || quality < 0 || quality > 2 || !IsVideoFrameRate(frame_rate) ||
      preference < 0 || preference > 2 || bitrate_mbps < 0 || bitrate_mbps > 100) return {};
  auto subscription = PreviewSubscription::Interactive(quality, frame_rate, preference, audio);
  subscription.request_id = request_id;
  subscription.max_bitrate_bps = bitrate_mbps * 1'000'000;
  return subscription.ToJson().dump();
}

inline bool IsVideoSubscriptionStatus(const nlohmann::json& message) {
  try {
    if (!message.is_object() || message.at("type") != "deskhub_preview_status" ||
        !message.at("version").is_number_integer() || message.at("version") != 1 ||
        !message.at("request_id").is_number_integer() || !message.at("accepted").is_boolean()) return false;
    const auto id = message.at("request_id").get<int64_t>();
    return id > 0 && id <= UINT32_MAX;
  } catch (...) { return false; }
}

inline std::string DisplayResolutionMessage(int display_id, const std::string& display_key,
                                            int width, int height, uint32_t request_id) {
  RemoteAction action{};
  action.type = display_resolution;
  action.resolution_change = {display_id, display_key, {width, height}, request_id, false};
  return action.to_json();
}

inline nlohmann::json NetworkReport(const MiniRtcNetTrafficStats& stats, MiniRtcTraversalMode mode) {
  const auto traffic = [](const MiniRtcInboundStats& in, const MiniRtcOutboundStats& out) {
    return nlohmann::json{{"inbound", in.bitrate}, {"outbound", out.bitrate}, {"loss", in.loss_rate}};
  };
  return {{"rtt", stats.rtt_ms}, {"mode", mode}, {"srtp", stats.srtp_active},
    {"localEndpoint", stats.local_endpoint}, {"remoteEndpoint", stats.remote_endpoint},
    {"decoder", std::string(stats.video_decoder, strnlen(stats.video_decoder, sizeof(stats.video_decoder)))},
    {"video", traffic(stats.video_inbound_stats, stats.video_outbound_stats)},
    {"audio", traffic(stats.audio_inbound_stats, stats.audio_outbound_stats)},
    {"data", traffic(stats.data_inbound_stats, stats.data_outbound_stats)},
    {"total", traffic(stats.total_inbound_stats, stats.total_outbound_stats)}};
}
}  // namespace crossdesk::mobile_controller

#endif
