#include "gui/features/devices/video_color_requests.h"
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
}
int main() {
  try {
    crossdesk::VideoColorRequests colors;
    auto hdr = colors.Begin("a", 0, 1);
    Check(bool(hdr) && !colors.Capture({"a", "b"}).hdr, "uncommitted mode reached capture");
    Check(!colors.Begin("a", 0, 0) && !colors.Begin("b", 1, 0), "pending request was overwritten or conflicted");
    Check(colors.Complete(*hdr, true) && colors.Capture({"a"}).hdr, "successful mode not applied");
    auto legacy = colors.Begin("a", -1, -1);
    Check(legacy && legacy->mode.hdr && colors.Complete(*legacy, true), "legacy settings reset HDR");
    auto full = colors.Begin("a", 1, 0);
    Check(full && !colors.Begin("b", 0, 1) && !colors.Begin("b", 1, 0), "transition discarded old/new reservation");
    Check(colors.Complete(*full, false) && colors.Capture({"a"}).hdr, "failed codec lost old HDR mode");
    auto off = colors.Begin("a", 0, 0);
    Check(off && colors.Complete(*off, true), "SDR switch failed");
    full = colors.Begin("b", 1, 0);
    Check(full && colors.Complete(*full, true) && colors.Capture({"a", "b"}).full_chroma, "full chroma switch failed");
    Check(!colors.Begin("a", 1, 1) && !colors.Begin("a", 0, 1), "invalid or conflicting combination accepted");
    auto stale = colors.Begin("b", 0, 0);
    colors.Remove("b");
    auto reconnect = colors.Begin("b", 0, 1);
    Check(stale && reconnect && !colors.Complete(*stale, true) && colors.Complete(*reconnect, true), "old connection changed new request");
    Check(!colors.Capture({}).hdr, "disconnect left HDR capture enabled");
    for (int iteration = 0; iteration < 100; ++iteration) {
      crossdesk::VideoColorRequests race;
      std::atomic<bool> start{false};
      std::atomic<int> accepted{0};
      const auto compete = [&](const char* id, bool hdr_mode) {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        const auto ticket = race.Begin(id, hdr_mode ? 0 : 1, hdr_mode ? 1 : 0);
        if (ticket && race.Complete(*ticket, true)) ++accepted;
      };
      std::thread a(compete, "a", true), b(compete, "b", false);
      start.store(true, std::memory_order_release); a.join(); b.join();
      const auto mode = race.Capture({"a", "b"});
      Check(accepted == 1 && mode.hdr != mode.full_chroma, "concurrent incompatible sessions both won");
    }
    std::cout << "Video color reservations, rollback, legacy settings, reconnect and concurrent conflicts passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
