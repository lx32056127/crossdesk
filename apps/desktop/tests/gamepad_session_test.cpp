#include "runtime/desktop_gamepad.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

using crossdesk::DesktopGamepad;
using crossdesk::GamepadDevices;
using crossdesk::GamepadReport;
using crossdesk::GamepadRumble;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
class Devices final : public GamepadDevices {
 public:
  bool available = true, connected = true, create_ok = true, update_ok = true;
  bool input = false, target = false;
  int opened = 0, created = 0, updates = 0, released = 0;
  GamepadReport physical{0x1000, 255, 100, -32768, 32767, -125, 42}, virtual_report{};
  GamepadRumble feedback{200, 150}, rumble{};
  std::vector<Device> Inputs() override { return {{1, "Test gamepad"}}; }
  bool OpenInput(uint32_t id) override { ++opened; return input = connected && id == 1; }
  std::optional<GamepadReport> Poll() override { return input && connected ? std::optional(physical) : std::nullopt; }
  void Rumble(GamepadRumble value) override { rumble = value; }
  void CloseInput() override { input = false; rumble = {}; }
  bool Available() override { return available; }
  bool CreateTarget() override { ++created; return target = create_ok && available; }
  bool UpdateTarget(const GamepadReport& report) override {
    if (!target || !update_ok) return false;
    virtual_report = report; ++updates; return true;
  }
  GamepadRumble Feedback() override { return feedback; }
  void DestroyTarget() override { if (target) ++released; target = false; virtual_report = {}; }
};
struct Pair {
  Devices *source = new Devices, *destination = new Devices;
  DesktopGamepad client{std::unique_ptr<GamepadDevices>(source)}, host{std::unique_ptr<GamepadDevices>(destination)};
  DesktopGamepad::Link controller{"host", "viewer-session", false}, sharing{"viewer", "host-session", true};
  DesktopGamepad::Clock::time_point now = DesktopGamepad::Clock::now();
  std::string last_start, last_input;
  int inputs = 0;
  DesktopGamepad::Send control = [this](const auto& link, std::string_view bytes) {
    Check(link == controller, "control sent to wrong peer");
    if (bytes.find("\"start\"") != std::string::npos) last_start = bytes;
    host.Receive(sharing, bytes.data(), bytes.size(), false, now); return true;
  };
  DesktopGamepad::Send reply = [this](const auto&, std::string_view bytes) {
    client.Receive(controller, bytes.data(), bytes.size(), false, now); return true;
  };
  DesktopGamepad::Send input = [this](const auto& link, std::string_view bytes) {
    Check(link == controller, "input broadcast to wrong peer");
    last_input = bytes; ++inputs;
    host.Receive(sharing, bytes.data(), bytes.size(), true, now); return true;
  };
  DesktopGamepad::Send none = [](const auto&, auto) { throw std::runtime_error("host sent physical input"); return false; };
  void Pump() {
    for (int i = 0; i < 4; ++i) { host.Tick({sharing}, reply, none, now); client.Tick({controller}, control, input, now); }
  }
  void Grant() { Check(host.Grant(sharing, true), "grant failed"); now += 2s; Pump(); }
  void Start() { Check(client.Start(controller, 1, control, now), "start failed"); Pump(); }
  void Inject(nlohmann::json value, bool datagram = true) {
    const auto bytes = "CDGP1" + value.dump();
    host.Receive(sharing, bytes.data(), bytes.size(), datagram, now); Pump();
  }
};
}
int main() {
  try {
    Pair pair; pair.Pump();
    Check(!pair.client.Start(pair.controller, 1, pair.control, pair.now) && pair.source->opened == 0,
          "unapproved session opened a physical gamepad");
    pair.Inject({{"id", 50u}, {"op", "start"}}, false);
    Check(!pair.destination->target, "unapproved start created a virtual target");

    Pair live; live.Pump(); live.Grant();
    Check(live.client.Start(live.controller, 1, live.control, live.now), "start setup");
    live.client.Tick({live.controller}, live.control, live.input, live.now);
    Check(live.inputs == 0, "input sent before virtual target readiness");
    live.Pump();
    Check(live.destination->virtual_report == live.source->physical && live.inputs == 1, "buttons/axes/triggers corrupted");
    live.host.Receive(live.sharing, live.last_start.data(), live.last_start.size(), false, live.now); live.Pump();
    Check(live.destination->created == 1, "duplicate start created another target");
    const auto original = nlohmann::json::parse(live.last_input.substr(5));
    auto state = original; state["seq"] = 100u; state["axes"][0] = UINT64_MAX;
    live.Inject(state);
    Check(live.destination->updates == 1, "out-of-range axis accepted");
    state = original; state["seq"] = 100u; state["axes"][0] = -32769;
    live.Inject(state); Check(live.destination->updates == 1, "negative out-of-range axis accepted");
    state = original; state["seq"] = 0u;
    live.Inject(state); Check(live.destination->updates == 1, "out-of-order report replayed");
    state = original; state["seq"] = 100u; state["run"] = state["run"].get<uint64_t>() + 1;
    live.Inject(state); Check(live.destination->updates == 1, "old or wrong run changed inputs");
    state = original; state["seq"] = 100u;
    const auto bytes = "CDGP1" + state.dump();
    live.host.Receive(live.sharing, bytes.data(), bytes.size(), true, live.now);
    live.now += 101ms; live.Pump();
    Check(live.destination->updates == 2, "stale report replayed instead of the fresh heartbeat");
    Check(live.source->rumble == live.destination->feedback, "rumble did not return to physical gamepad");
    live.client.Stop(live.controller, live.control, live.now); live.Pump();
    Check(!live.source->input && !live.destination->target && live.source->rumble == GamepadRumble{} &&
          live.destination->virtual_report == GamepadReport{}, "stop left buttons or rumble active");
    live.Start(); live.Inject(original);
    Check(live.destination->virtual_report == live.source->physical, "stale run affected the restarted target");
    live.host.Grant(live.sharing, false);
    Check(!live.destination->target && live.destination->virtual_report == GamepadReport{}, "revoke did not release inputs");
    live.now += 2s; live.Pump(); Check(!live.source->input, "revoke left source active");
    live.Grant(); live.Start();
    live.host.Tick({}, live.reply, live.none, live.now); live.client.Tick({}, live.control, live.input, live.now);
    Check(!live.source->input && !live.destination->target, "disconnect did not release both endpoints");
    live.Pump(); Check(!live.host.Snapshot(live.sharing).allowed, "reconnection retained grant");

    Pair isolated; isolated.Pump(); isolated.Grant(); isolated.Start();
    const DesktopGamepad::Link other{"other-controller", "another-session", true};
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.none, isolated.now);
    Check(isolated.host.Grant(other, true), "second controller grant failed");
    const auto contender = std::string("CDGP1{\"id\":1,\"op\":\"start\"}");
    isolated.host.Receive(other, contender.data(), contender.size(), false, isolated.now);
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.none, isolated.now);
    Check(isolated.host.Snapshot(other).error == "busy" && isolated.destination->created == 1,
          "another controller stole the virtual target");
    auto valid_input = nlohmann::json::parse(isolated.last_input.substr(5));
    valid_input["seq"] = 2u; valid_input["buttons"] = 0u;
    const auto isolated_packet = "CDGP1" + valid_input.dump();
    for (int i = 0; i < 200; ++i)
      isolated.host.Receive(other, isolated_packet.data(), isolated_packet.size(), true, isolated.now);
    isolated.host.Receive(isolated.sharing, isolated_packet.data(), isolated_packet.size(), true, isolated.now);
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.none, isolated.now);
    Check(isolated.destination->updates == 2 && isolated.destination->virtual_report.buttons == 0,
          "another authorized controller displaced the owner's input queue");

    Pair lost; lost.Pump(); lost.Grant(); lost.Start();
    const auto old_packet = lost.last_input;
    lost.now += 500ms; lost.host.Tick({lost.sharing}, lost.reply, lost.none, lost.now);
    Check(!lost.destination->target && lost.host.Snapshot(lost.sharing).error == "input_timeout", "lost datagrams left held buttons");
    lost.host.Receive(lost.sharing, old_packet.data(), old_packet.size(), true, lost.now); lost.Pump();
    Check(!lost.destination->target, "late datagram revived expired target");

    Pair unplug; unplug.Pump(); unplug.Grant(); unplug.Start(); unplug.source->connected = false; unplug.Pump();
    Check(!unplug.source->input && !unplug.destination->target && unplug.client.Snapshot(unplug.controller).error == "input_disconnected",
          "physical unplug did not release or retain error");
    Pair missing; missing.destination->available = false; missing.Pump();
    Check(!missing.host.Grant(missing.sharing, true) && !missing.client.Snapshot(missing.controller).available, "missing driver accepted");
    Pair failure; failure.Pump(); failure.Grant(); failure.destination->create_ok = false;
    failure.Start(); Check(!failure.source->input && !failure.destination->target, "driver creation failure left active input");
    Pair timeout; timeout.Pump(); timeout.Grant();
    Check(timeout.client.Start(timeout.controller, 1, [](const auto&, auto) { return true; }, timeout.now), "timeout setup");
    timeout.client.Tick({timeout.controller}, timeout.control, timeout.input, timeout.now + 6s);
    Check(!timeout.source->input && !timeout.client.Snapshot(timeout.controller).known, "start timeout retained physical gamepad");
    timeout.client.Shutdown(); timeout.client.Tick({timeout.controller}, timeout.control, timeout.input);
    std::cout << "Gamepad grants, readiness, target isolation, axes, stale/reordered inputs, rumble, timeout and release passed (fake devices)\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
