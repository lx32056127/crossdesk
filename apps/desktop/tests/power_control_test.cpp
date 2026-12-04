#include "runtime/desktop_power_control.h"
#include <nlohmann/json.hpp>
#include <array>
#include <iostream>
#include <stdexcept>

using crossdesk::DesktopPowerControl;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string Command(uint64_t id, const char* operation, int64_t delay = 0) {
  return "CDPW1" + nlohmann::json{{"id", id}, {"op", operation}, {"delay", delay}}.dump();
}
struct Pair {
  int executions = 0;
  std::string executed, last_command, failure;
  DesktopPowerControl host{true, [this](std::string_view action) {
    ++executions; executed = action; return failure;
  }};
  DesktopPowerControl client{false, {}};
  DesktopPowerControl::Link controller{"host", "viewer-session", false};
  DesktopPowerControl::Link sharing{"viewer", "host-session", true};
  DesktopPowerControl::Clock::time_point now = DesktopPowerControl::Clock::now();
  DesktopPowerControl::Send to_host = [this](const auto&, std::string_view bytes) {
    if (bytes.find("\"op\":\"query\"") == std::string::npos) last_command = bytes;
    host.Receive(sharing, bytes.data(), bytes.size(), now); return true;
  };
  DesktopPowerControl::Send to_client = [this](const auto&, std::string_view bytes) {
    client.Receive(controller, bytes.data(), bytes.size(), now); return true;
  };
  void Pump() {
    for (int i = 0; i < 3; ++i) {
      host.Tick({sharing}, to_client, now);
      client.Tick({controller}, to_host, now);
    }
  }
  void Grant() {
    Check(host.Grant(sharing, true), "grant failed");
    now += 2s; Pump();
    Check(client.Snapshot(controller, now).allowed, "grant not visible to client");
  }
  void Request(const char* action, unsigned delay = 0) {
    Check(client.Request(controller, action, delay, to_host, now), "request not sent"); Pump();
  }
};
}
int main() {
  try {
    Pair pair; pair.Pump();
    Check(pair.client.Snapshot(pair.controller).known && !pair.client.Snapshot(pair.controller).allowed,
          "fresh connection must require separate grant");
    Check(!pair.client.Request(pair.controller, "shutdown", 0, pair.to_host, pair.now), "client bypassed grant");
    pair.Grant();
    pair.Request("shutdown", 90);
    Check(pair.executions == 0 && pair.host.Snapshot(pair.sharing, pair.now).remaining_seconds == 90,
          "scheduled shutdown ran immediately");
    pair.now += 89s; pair.Pump();
    Check(pair.executions == 0 && pair.host.Snapshot(pair.sharing, pair.now).remaining_seconds == 1,
          "monotonic countdown inaccurate");
    pair.Request("cancel");
    pair.now += 30s; pair.Pump();
    Check(pair.executions == 0 && pair.host.Snapshot(pair.sharing, pair.now).state == "cancelled",
          "cancelled operation executed");
    pair.Request("restart", 20);
    Check(pair.host.Grant(pair.sharing, false), "revoke failed");
    pair.now += 30s; pair.Pump();
    Check(pair.executions == 0, "revoked operation executed");
    pair.Grant();
    pair.Request("lock");
    Check(pair.executions == 1 && pair.executed == "lock", "lock was not executed once");
    pair.host.Receive(pair.sharing, pair.last_command.data(), pair.last_command.size(), pair.now); pair.Pump();
    Check(pair.executions == 1, "replayed request executed twice");
    pair.Request("shutdown", 60);
    pair.host.Tick({}, pair.to_client, pair.now);
    pair.now += 90s; pair.Pump();
    Check(pair.executions == 1 && !pair.host.Snapshot(pair.sharing).allowed,
          "disconnect retained power task or permission");

    Pair failed; failed.Pump(); failed.Grant();
    failed.failure = "privilege_required"; failed.Request("restart");
    failed.now += 2s; failed.Pump();
    Check(failed.executions == 1 && failed.client.Snapshot(failed.controller).state == "failed" &&
          failed.client.Snapshot(failed.controller).error == "privilege_required", "OS failure was reported as success");

    Pair denied; denied.Pump();
    auto packet = Command(50, "shutdown");
    denied.host.Receive(denied.sharing, packet.data(), packet.size(), denied.now); denied.Pump();
    Check(denied.executions == 0 && denied.host.Snapshot(denied.sharing).error == "permission_required",
          "host accepted unauthorized command");
    denied.host.Grant(denied.sharing, true);
    for (const int64_t delay : std::array<int64_t, 3>{-1, 86401, INT64_MAX}) {
      packet = Command(100, "shutdown", delay);
      denied.host.Receive(denied.sharing, packet.data(), packet.size(), denied.now); denied.Pump();
    }
    Check(denied.executions == 0, "invalid delay executed");
    packet = Command(51, "lock");
    denied.host.Receive(denied.sharing, packet.data(), packet.size(), denied.now); denied.Pump();
    Check(denied.executions == 1, "invalid packet poisoned sequence tracking");
    packet = Command(52, "shutdown");
    denied.host.Receive({"viewer", "old-session", true}, packet.data(), packet.size(), denied.now); denied.Pump();
    Check(denied.executions == 1, "old session accepted");
    denied.host.Receive(denied.sharing, packet.data(), packet.size(), denied.now);
    denied.host.Tick({}, denied.to_client, denied.now);
    Check(denied.executions == 1, "queued command survived disconnect");

    Pair stalled; stalled.Pump(); stalled.Grant();
    packet = Command(50, "shutdown");
    stalled.host.Receive(stalled.sharing, packet.data(), packet.size(), stalled.now);
    stalled.now += 6s; stalled.Pump();
    Check(stalled.executions == 0, "expired queued command executed after a stalled UI");

    Pair arbitration; arbitration.Pump(); arbitration.Grant();
    arbitration.Request("shutdown", 60);
    const DesktopPowerControl::Link other{"second-viewer", "second-session", true};
    arbitration.host.Tick({arbitration.sharing, other}, arbitration.to_client, arbitration.now);
    Check(arbitration.host.Grant(other, true), "second grant failed");
    packet = Command(1, "lock");
    arbitration.host.Receive(other, packet.data(), packet.size(), arbitration.now);
    arbitration.host.Tick({arbitration.sharing, other}, arbitration.to_client, arbitration.now);
    Check(arbitration.executions == 0 && arbitration.host.Snapshot(other).error == "busy",
          "second controller replaced a scheduled operation");
    packet = Command(2, "cancel");
    arbitration.host.Receive(other, packet.data(), packet.size(), arbitration.now);
    arbitration.host.Tick({arbitration.sharing, other}, arbitration.to_client, arbitration.now);
    Check(arbitration.host.Snapshot(arbitration.sharing, arbitration.now).state == "scheduled",
          "second controller cancelled another controller's task");

    DesktopPowerControl unsupported(false, {});
    unsupported.Tick({denied.sharing}, denied.to_client);
    Check(!unsupported.Grant(denied.sharing, true), "unsupported host enabled power commands");
    Pair timeout; timeout.Pump(); timeout.Grant();
    Check(!timeout.client.Request(timeout.controller, "lock", 0,
        [](const auto&, auto) { return false; }, timeout.now), "failed send accepted");
    Check(!timeout.client.Snapshot(timeout.controller).waiting, "failed send retained pending request");
    Check(timeout.client.Request(timeout.controller, "lock", 0,
        [](const auto&, auto) { return true; }, timeout.now), "timeout setup");
    timeout.client.Tick({timeout.controller}, timeout.to_host, timeout.now + 11s);
    Check(!timeout.client.Snapshot(timeout.controller).known && !timeout.client.Snapshot(timeout.controller).allowed,
          "timed out peer retained confirmed authorization");
    std::cout << "Power grants, schedule/cancel, replay, revocation, disconnect and OS failure passed (mock executor only)\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
