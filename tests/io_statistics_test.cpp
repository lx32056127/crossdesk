#undef NDEBUG
#include "io_statistics.h"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <vector>

int main() {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<minirtc::IOStatistics::NetTrafficStats> reports;
  minirtc::IOStatistics* source = nullptr;
  minirtc::IOStatistics statistics([&](const auto& report) {
    std::lock_guard lock(mutex);
    reports.push_back(report);
    if (reports.size() == 1) {
      // Traffic arriving during the reporting callback belongs to the next
      // interval, including QUIC bytes that have no RTP sequence numbers.
      source->UpdateDataInboundBytes(1000000);
      source->UpdateDataOutboundBytes(1500000);
    }
    changed.notify_all();
  });
  source = &statistics;
  statistics.UpdateVideoInboundBytes(1875000);  // 15 Mbps, above the old overflow.
  statistics.UpdateVideoOutboundBytes(2500000);
  statistics.UpdateAudioInboundBytes(24000);
  statistics.UpdateAudioOutboundBytes(16000);
  statistics.UpdateDataInboundBytes(4000000);
  statistics.UpdateDataOutboundBytes(5000000);
  statistics.Start();
  {
    std::unique_lock lock(mutex);
    assert(changed.wait_for(lock, std::chrono::seconds(5), [&] { return reports.size() >= 2; }));
  }
  statistics.Stop();
  const auto& first = reports[0];
  assert(first.video_inbound_stats.bitrate == 15000000);
  assert(first.video_outbound_stats.bitrate == 20000000);
  assert(first.audio_inbound_stats.bitrate == 192000);
  assert(first.audio_outbound_stats.bitrate == 128000);
  assert(first.data_inbound_stats.bitrate == 32000000);
  assert(first.data_outbound_stats.bitrate == 40000000);
  assert(first.total_inbound_stats.bitrate == 47192000);
  assert(first.total_outbound_stats.bitrate == 60128000);
  const auto& second = reports[1];
  assert(second.video_inbound_stats.bitrate == 0);
  assert(second.audio_inbound_stats.bitrate == 0);
  assert(second.data_inbound_stats.bitrate == 8000000);
  assert(second.data_outbound_stats.bitrate == 12000000);
  assert(second.data_inbound_stats.rtp_packet_count == 0);
  assert(second.data_outbound_stats.rtp_packet_count == 0);
  assert(second.data_inbound_stats.loss_rate == 0);
  std::puts("IO statistics: high bitrate, interval reset and non-RTP data passed");
}
