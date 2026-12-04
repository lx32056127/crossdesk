#include "runtime/desktop_wake_on_lan.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

using crossdesk::DesktopWakeOnLan;
using namespace crossdesk::wake_on_lan;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Pair {
  int calls = 0;
  Target received;
  std::string failure, last;
  DesktopWakeOnLan host{true, [&](const Target& target) { ++calls; received = target; return failure; }};
  DesktopWakeOnLan client{false, {}};
  DesktopWakeOnLan::Link sharing{"controller", "host-epoch", true}, control{"proxy", "viewer-epoch", false};
  DesktopWakeOnLan::Clock::time_point now = DesktopWakeOnLan::Clock::now();
  DesktopWakeOnLan::Send to_host = [&](const auto&, std::string_view bytes) {
    if (bytes.find("\"op\":\"wake\"") != std::string_view::npos) last = bytes;
    host.Receive(sharing, bytes.data(), bytes.size(), now); return true;
  };
  DesktopWakeOnLan::Send to_client = [&](const auto&, std::string_view bytes) {
    client.Receive(control, bytes.data(), bytes.size(), now); return true;
  };
  void Pump() { for (int i = 0; i < 3; ++i) { host.Tick({sharing}, to_client, now); client.Tick({control}, to_host, now); } }
  void Grant() {
    Check(host.Grant(sharing, true, {"02-11-22-33-44-55", "192.168.1.255"}), "grant failed");
    now += 2s; Pump();
  }
};
std::string Request(uint64_t id, uint64_t grant) {
  return "CDWL1" + nlohmann::json{{"id", id}, {"grant", grant}, {"op", "wake"}}.dump();
}
}
int main() {
  try {
    Check(Mac("001122334455") == Mac("00:11:22:33:44:55") && Mac("02-AA-bb-CC-dd-EE").has_value(), "MAC parsing failed");
    for (auto mac : {"00:00:00:00:00:00", "FF:FF:FF:FF:FF:FF", "01:11:22:33:44:55", "00:11-22:33:44:55", "0011223344gg", "00:11:22:33:44:55extra"})
      Check(!Mac(mac), "invalid/multicast MAC accepted");
    for (auto ip : {"127.0.0.1", "224.0.0.1", "0.0.0.0", "192.168.1.256", "192.168.01.255", "host.example", "192.168.1.255:9"})
      Check(!Normalize({"00:11:22:33:44:55", ip}), "invalid broadcast accepted");
    auto packet = MagicPacket("00:11:22:33:44:55");
    Check(packet && packet->size() == 102, "wrong magic packet size");
    for (size_t i = 0; i < 6; ++i) Check((*packet)[i] == 255, "missing magic prefix");
    for (size_t i = 6; i < packet->size(); ++i) Check((*packet)[i] == ((i - 6) % 6) * 17, "magic packet MAC is not repeated 16 times");
    const auto address = *Ipv4("192.168.1.20");
    Check(BroadcastMatches(address, 24, *Ipv4("192.168.1.255")) && BroadcastMatches(address, 24, UINT32_MAX), "local broadcast rejected");
    Check(!BroadcastMatches(address, 24, *Ipv4("192.168.2.255")) && !BroadcastMatches(address, 24, address) &&
          !BroadcastMatches(address, 32, UINT32_MAX) && !BroadcastMatches(*Ipv4("127.0.0.1"), 8, UINT32_MAX), "non-local destination accepted");

    Pair p; p.Pump();
    Check(p.client.Snapshot(p.control).known && !p.client.Request(p.control, p.to_host, p.now), "missing grant allowed wake");
    auto denied = Request(50, 0); p.host.Receive(p.sharing, denied.data(), denied.size(), p.now); p.Pump();
    Check(p.calls == 0 && p.host.Snapshot(p.sharing).error == "permission_required", "host omitted permission check");
    // Continue with a fresh connection after injecting a higher request ID.
    p.host.Tick({}, p.to_client, p.now); p.client.Tick({}, p.to_host, p.now); p.Pump(); p.Grant();
    Check(p.client.Request(p.control, p.to_host, p.now), "authorized request failed"); p.Pump();
    Check(p.calls == 1 && p.received == Target{"02:11:22:33:44:55", "192.168.1.255"} && p.client.Snapshot(p.control).sent, "wrong wake target or acknowledgement");
    p.host.Receive(p.sharing, p.last.data(), p.last.size(), p.now); p.Pump();
    Check(p.calls == 1, "replayed request sent another broadcast");
    Check(p.client.Request(p.control, p.to_host, p.now), "rate test setup failed"); p.Pump();
    Check(p.calls == 1 && p.client.Snapshot(p.control).error == "rate_limited", "broadcast flooding was not limited");

    Pair changed; changed.Pump(); changed.Grant();
    Check(changed.client.Request(changed.control, changed.to_host, changed.now), "queued wake failed");
    Check(changed.host.Grant(changed.sharing, true, {"02:11:22:33:44:66", "192.168.1.255"}), "target change failed");
    changed.Pump(); Check(changed.calls == 0, "queued request used a different target after regrant");
    changed.now += 2s; changed.Pump();
    Check(changed.client.Request(changed.control, changed.to_host, changed.now), "new grant not usable"); changed.Pump();
    Check(changed.calls == 1 && changed.received.mac == "02:11:22:33:44:66", "new grant used old target");

    Pair revoked; revoked.Pump(); revoked.Grant();
    revoked.client.Request(revoked.control, revoked.to_host, revoked.now);
    revoked.host.Grant(revoked.sharing, false, {}); revoked.Pump();
    Check(revoked.calls == 0, "revoked queued request executed");
    revoked.Grant(); revoked.client.Request(revoked.control, revoked.to_host, revoked.now);
    revoked.host.Tick({}, revoked.to_client, revoked.now); revoked.Pump();
    Check(revoked.calls == 0 && !revoked.host.Snapshot(revoked.sharing).allowed, "disconnect retained grant or queued operation");

    Pair failed; failed.Pump(); failed.Grant(); failed.failure = "broadcast_not_on_local_network";
    failed.client.Request(failed.control, failed.to_host, failed.now); failed.Pump();
    Check(!failed.client.Snapshot(failed.control).sent && failed.client.Snapshot(failed.control).error == failed.failure, "network failure reported boot success");
    Pair stale; stale.Pump(); stale.Grant(); stale.client.Request(stale.control, stale.to_host, stale.now);
    stale.now += 6s; stale.Pump(); Check(stale.calls == 0, "expired request executed after UI stall");
    Pair timeout; timeout.Pump(); timeout.Grant();
    Check(timeout.client.Request(timeout.control, [](const auto&, auto) { return true; }, timeout.now), "timeout setup failed");
    timeout.client.Tick({timeout.control}, timeout.to_host, timeout.now + 11s);
    Check(!timeout.client.Snapshot(timeout.control).known && !timeout.client.Snapshot(timeout.control).allowed, "timeout retained authority");

    Pair foreign; foreign.Pump(); foreign.Grant();
    const auto old = Request(100, foreign.host.Snapshot(foreign.sharing).grant);
    foreign.host.Receive({"controller", "old-epoch", true}, old.data(), old.size(), foreign.now); foreign.Pump();
    Check(foreign.calls == 0, "old connection sent wake packet");
    std::cout << "WoL magic packet, local subnet, fixed-target grants, replay, rate limit, revocation, disconnect and failures passed (mock sender)\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
