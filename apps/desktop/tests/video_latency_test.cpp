#include "rendering/video_latency.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace crossdesk;
using namespace std::chrono_literals;

namespace {
void Check(bool passed, const char* reason) {
  if (!passed) throw std::runtime_error(reason);
}
bool Near(double a, double b) { return std::abs(a - b) < 0.00001; }
}  // namespace

int main() {
  try {
    auto stats = std::make_shared<VideoLatencyStats>();
    auto now = VideoLatencyStats::Clock::time_point{} + 10s;
    // One hundred real presentations: capture->receive is 10 ms, the
    // rendering endpoint varies from 1 to 100 ms after receive.
    for (int i = 1; i <= 100; ++i) {
      const auto frame = stats->Frame(1'000'000, 1'010'000, now);
      frame.MarkPresented(now + std::chrono::milliseconds(i));
      now += 1ms;
    }
    auto value = stats->Get(now + 100ms);
    Check(value && value->samples == 100 && !value->estimated, "real sample count");
    Check(Near(value->average_ms, 60.5) && Near(value->p50_ms, 60) &&
          Near(value->p95_ms, 105) && Near(value->p99_ms, 109), "quantiles");
    Check(value->split_samples == 100 && Near(value->capture_to_receive_ms, 10) &&
          Near(value->receive_to_endpoint_ms, 50.5), "latency split");
    const auto estimate = stats->Frame(1'000'000, 1'020'000, now);
    estimate.MarkEstimated(now + 2ms);
    Check(stats->Get(now + 3ms)->samples == 100, "estimate mixed with real endpoints");
    stats->Reset(now);
    const auto upgrade = stats->Frame(1'000'000, 1'010'000, now);
    upgrade.MarkEstimated(now + 5ms);
    Check(stats->Get(now + 6ms)->estimated, "estimate lost");
    upgrade.MarkPresented(now + 9ms);
    upgrade.MarkEstimated(now + 10ms);
    upgrade.MarkPresented(now + 11ms);
    value = stats->Get(now + 12ms);
    Check(value && value->samples == 1 && !value->estimated && Near(value->average_ms, 19),
          "upgrade or redraw counted twice");
    Check(Near(value->p95_ms, 19) && Near(value->receive_to_endpoint_ms, 9), "upgraded split");
    Check(!stats->Get(now + 2s), "expired statistics retained");
    upgrade.MarkPresented(now + 2s);
    Check(!stats->Get(now + 2s), "expired frame revived");
    stats->Frame(0, 1'010'000, now).MarkPresented(now + 3ms);
    Check(!stats->Get(now + 3ms), "invalid capture clock counted");
    for (int i = 0; i < 300; ++i) {
      auto frame = stats->Frame(1'000'000, 1'010'000, now + i * 1ms);
      frame.MarkEstimated(now + i * 1ms + 5ms);
    }
    value = stats->Get(now + 310ms);
    Check(value && value->samples == 240 && Near(value->p99_ms, 15), "bounded rolling samples");
    std::cout << "video latency quantiles, endpoint upgrades and expiration passed\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
