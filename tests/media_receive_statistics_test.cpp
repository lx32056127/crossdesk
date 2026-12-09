#include "audio_channel_receive.h"
#include "receiver_rtt.h"
#include "video_channel_receive.h"
#include "rtp_packetizer_h265.h"
#include "rtp_fec.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>

using namespace std::chrono_literals;
using namespace minirtc;
namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

void CheckPeerLiveness() {
  ReceiverRtt rtt;
  int64_t now_us = 0;
  const auto probe = [&] {
    now_us += 1'000'000;
    const auto ntp = static_cast<uint64_t>(now_us / 1'000'000) << 32;
    rtt.Probe(42, ntp, now_us);
    return static_cast<uint32_t>(ntp >> 16);
  };
  uint32_t last_rr = 0;
  for (int i = 0; i < 15; ++i) last_rr = probe();
  Check(!rtt.PeerTimedOut(), "legacy peer never confirmed support for RTCP probes");
  Check(rtt.Receive({42, last_rr, 0}, 42, now_us + 1000).has_value(),
        "valid probe response was not recognized");

  for (int i = 0; i < 10; ++i) {
    Check(!rtt.PeerTimedOut(), "peer expired before ten unanswered probes");
    last_rr = probe();
  }
  Check(rtt.PeerTimedOut(), "silent peer did not expire after ten probes");
  Check(!rtt.Receive({43, last_rr, 0}, 42, now_us + 1000),
        "mismatched RTCP reply counted as peer activity");
  Check(rtt.PeerTimedOut(), "mismatched reply renewed the peer deadline");

  rtt.OnInboundTraffic();
  Check(!rtt.PeerTimedOut(), "inbound media did not renew the peer deadline");
  for (int i = 0; i < 10; ++i) last_rr = probe();
  rtt.Reset();
  Check(!rtt.PeerTimedOut(), "new network route inherited an expired deadline");
  Check(!rtt.Receive({42, last_rr, 0}, 42, now_us + 1000),
        "reply from previous route was accepted");
  for (int i = 0; i < 10; ++i) probe();
  Check(rtt.PeerTimedOut(), "peer support was lost when the route changed");
}
}
int main() {
  try {
    CheckPeerLiveness();
    std::cout << "RTCP peer liveness, compatibility and route changes passed\n";
    std::mutex mutex;
    std::condition_variable changed;
    bool delivered = false, reported = false, content_ok = false;
    IOStatistics::NetTrafficStats report{};
    auto statistics = std::make_shared<IOStatistics>([&](const auto& value) {
      std::lock_guard lock(mutex);
      if (!reported) report = value;
      reported = true; changed.notify_all();
    });
    auto clock = std::make_shared<SystemClock>();
    std::vector<uint8_t> frame{0, 0, 0, 1, 19 << 1, 1, 0x80};
    frame.resize(4096, 0x45);
    VideoChannelReceive video("Display1", 42, 43, clock, nullptr, statistics,
        [&](std::unique_ptr<ReceivedFrame> value) {
          std::lock_guard lock(mutex);
          delivered = true;
          content_ok = value->Size() == frame.size() + 7 &&
              std::memcmp(value->Buffer() + 7, frame.data(), frame.size()) == 0;
          changed.notify_all();
        });
    video.SetFecEnabled(true);
    video.Initialize(rtp::H265);
    RtpPacketizerH265 packetizer(42);
    Check(packetizer.SetMaxPayloadSize(512), "payload limit");
    auto packets = packetizer.Build(frame.data(), frame.size(), 3000, false);
    RtpFecSender fec;
    FecSymbols repairs;
    const auto now = clock->CurrentTimeMs();
    for (const auto& packet : packets) {
      auto result = fec.AddPacket(packet->Buffer().data(), packet->Size(), 43, now, true);
      for (auto& bytes : result) repairs.push_back(std::move(bytes));
    }
    Check(!repairs.empty(), "FEC sender produced no repair packet");
    uint32_t video_bytes = 0, audio_bytes = 0;
    const auto receive_video = [&](const uint8_t* bytes, size_t size) {
      video_bytes += static_cast<uint32_t>(size);
      Check(video.OnReceiveRtpPacket(reinterpret_cast<const char*>(bytes), size) == 0, "video RTP rejected");
    };
    // Drop one real network fragment; FEC reconstructs it locally. Its bytes
    // must not appear as a second network arrival in the bandwidth panel.
    for (size_t i = 0; i < packets.size(); ++i)
      if (i != 2) receive_video(packets[i]->Buffer().data(), packets[i]->Size());
    for (const auto& repair : repairs) receive_video(repair.data(), repair.size());
    {
      std::unique_lock lock(mutex);
      Check(changed.wait_for(lock, 1s, [&] { return delivered; }) && content_ok, "FEC did not restore complete HEVC content");
    }
    // Count even an obsolete retransmission and repeated repair once each.
    receive_video(packets[2]->Buffer().data(), packets[2]->Size());
    receive_video(repairs[0].data(), repairs[0].size());
    auto padding = packetizer.BuildPadding(256, 6000, false);
    for (const auto& packet : padding) receive_video(packet->Buffer().data(), packet->Size());
    video.Destroy();

    unsigned audio_frames = 0;
    AudioChannelReceive audio("audio", 44, clock, nullptr, statistics,
        [&](const char*, size_t, uint16_t, uint32_t) { ++audio_frames; });
    audio.Initialize(rtp::OPUS);
    auto audio_packetizer = RtpPacketizer::Create(rtp::OPUS, 44);
    std::vector<uint8_t> opus(120, 0x55);
    auto audio_packets = audio_packetizer->Build(opus.data(), opus.size(), 480, false);
    for (const auto& packet : audio_packets) {
      audio_bytes += packet->Size();
      Check(audio.OnReceiveRtpPacket(reinterpret_cast<const char*>(packet->Buffer().data()), packet->Size()) == 0,
            "audio RTP rejected");
    }
    Check(audio_frames == audio_packets.size(), "audio payload not delivered");
    statistics->Start();
    {
      std::unique_lock lock(mutex);
      Check(changed.wait_for(lock, 3s, [&] { return reported; }), "missing statistics");
    }
    statistics->Stop();
    std::cout << "Video wire bytes=" << video_bytes << ", reported=" << report.video_inbound_stats.bitrate / 8
              << "; audio wire bytes=" << audio_bytes << ", reported=" << report.audio_inbound_stats.bitrate / 8 << '\n';
    Check(report.video_inbound_stats.bitrate == video_bytes * 8, "video bytes double-counted or FEC reconstruction counted as network traffic");
    Check(report.audio_inbound_stats.bitrate == audio_bytes * 8, "audio bytes double-counted");
    Check(report.total_inbound_stats.bitrate == (video_bytes + audio_bytes) * 8, "total receive bandwidth mismatch");
    std::cout << "Media wire accounting, local FEC repair, duplicates and padding passed\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
  }
}
