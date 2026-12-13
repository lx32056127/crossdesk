#include <display_stream_id.h>
#include <remote_action.h>
#include "runtime/display_subscriptions.h"
#include "runtime/remote_session.h"
#include "features/devices/capture_stream_schedule.h"

#include <iostream>
#include <stdexcept>
using namespace crossdesk;
using namespace std::chrono_literals;
namespace {
void Check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
}
int main() {
  try {
    for (int i = 0; i < 32; ++i) Check(DisplayStreamIndex(MakeDisplayStreamId(i)) == i, "display ID round trip");
    for (const auto* id : {"", "Display", "Display0", "Display01", "Display33", "Display1x", "display1", "Display-1", "Display999999999"})
      Check(DisplayStreamIndex(id) == -1, "invalid display ID selected a screen");
    auto message = DisplaySubscription{1, {2, 0}}.ToJson();
    Check(DisplaySubscription::Parse(message)->displays == std::vector<int>({0, 2}), "canonical order");
    for (const auto& invalid : {nlohmann::json::array(), nlohmann::json::array({0, 0}),
         nlohmann::json::array({-1}), nlohmann::json::array({32}), nlohmann::json::array({0.5}),
         nlohmann::json::array({UINT64_MAX}), nlohmann::json::array({0,1,2,3,4,5,6,7,8})}) {
      auto bad = message; bad["displays"] = invalid;
      Check(!DisplaySubscription::Parse(bad), "invalid subscription accepted");
    }
    for (const auto& invalid : {nlohmann::json(0), nlohmann::json(-1), nlohmann::json(UINT64_MAX), nlohmann::json(1.5)}) {
      auto bad = message; bad["request_id"] = invalid;
      Check(!DisplaySubscription::Parse(bad), "invalid sequence accepted");
    }
    DisplaySubscriptions subscriptions;
    Check(subscriptions.Wants("legacy", 1, 1) && !subscriptions.Wants("legacy", 0, 1), "legacy receives extra capture");
    Check(subscriptions.Set("alice", {5, {2, 0}}, 4), "first subscription");
    Check(subscriptions.Set("alice", {5, {0, 2}}, 4), "idempotent retry");
    Check(!subscriptions.Set("alice", {5, {1}}, 4) && !subscriptions.Set("alice", {4, {1}}, 4), "stale request changed screens");
    Check(subscriptions.Wants("alice", 2, 1) && !subscriptions.Wants("alice", 1, 1), "connection isolation");
    Check(subscriptions.Set("bob", {1, {1}}, 4), "second connection");
    Check(subscriptions.Wanted({"alice", "bob"}) == std::set<int>({0, 1, 2}), "active capture union");
    Check(subscriptions.Targets("alice", 1) == std::vector<int>({0, 2}) &&
          subscriptions.Targets("legacy", 1) == std::vector<int>({1}), "secure desktop targets changed legacy or lost secondary viewer");
    Check(subscriptions.Wanted({"bob"}) == std::set<int>({1}), "disconnected subscription leaked into captures");
    Check(subscriptions.Set("alice", {6, {0}}, 4) && !subscriptions.Subscribed("alice", 2), "window close retained subscription");
    Check(!subscriptions.Set("alice", {7, {4}}, 4), "nonexistent monitor accepted");
    Check(subscriptions.Set("resource", {1, {0,1,2,3,4,5,6,7}}, 32), "capture bound");
    Check(!subscriptions.Set("overflow", {1, {8}}, 32), "unbounded concurrent capture union");
    subscriptions.Remove("resource");
    subscriptions.Remove("alice");
    Check(subscriptions.Set("alice", {1, {3}}, 4), "reconnect could not restart sequence");
    subscriptions.Remove("alice");
    Check(subscriptions.Set("alice", {UINT32_MAX, {0}}, 4) && subscriptions.Set("alice", {1, {1}}, 4), "sequence wrap rejected");
    Check(!subscriptions.Set("alice", {UINT32_MAX, {0}}, 4), "stale sequence across wrap accepted");

    using Session = gui_detail::RemoteSession;
    auto connection = std::make_shared<Session>();
    auto secondary = std::make_shared<Session>();
    connection->display_frames_[1] = secondary;
    auto& warning = connection->remote_service_warning_;
    warning.Observe(false, 0);
    Check(!warning.Visible(3000), "a single missed service poll raised a warning");
    for (uint64_t ms = 3000; ms < 9000; ms += 250) {
      warning.Observe(ms % 1000 == 0, ms);
      Check(!warning.Visible(ms), "intermittent service failures raised a warning");
    }
    warning.Observe(true, 9000);
    for (uint64_t ms = 9250; ms < 12250; ms += 500) {
      warning.Observe(false, ms);
      Check(!warning.Visible(ms), "service warning appeared too early");
    }
    warning.Observe(false, 12250);
    Check(warning.Visible(12250), "sustained service outage was hidden");
    warning.Observe(true, 12500);
    Check(!warning.Visible(12500), "service recovery left a stale warning");
    for (uint64_t ms = 13000; ms <= 19000; ms += 500) {
      warning.Observe(false, ms);
      Check(!warning.Visible(ms), "a second outage rearmed the session warning");
    }
    warning = {};
    for (uint64_t ms = 20000; ms <= 26000; ms += 500) {
      warning.Observe(false, ms);
      Check(warning.Visible(ms) == (ms >= 23000 && ms < 26000),
            "reconnect did not reset the service warning lifetime");
    }
    Check(Session::FrameForStream(connection, "old-plugin-name") == connection, "legacy callback routing changed");
    connection->multiple_displays_supported_ = true;
    auto first = Session::FrameForStream(connection, "Display1");
    auto second = Session::FrameForStream(connection, "Display2");
    Check(first == connection && second == secondary, "monitor frames share a buffer");
    first->front_frame_ = std::make_shared<std::vector<unsigned char>>(8, 0x11);
    second->front_frame_ = std::make_shared<std::vector<unsigned char>>(8, 0x22);
    Check(first->front_frame_->at(0) == 0x11 && second->front_frame_->at(0) == 0x22 &&
          first->video_latency_ != second->video_latency_, "frame/latency isolation");
    Check(!Session::FrameForStream(connection, "Display3") &&
          !Session::FrameForStream(connection, "Display01"), "unsubscribed/malformed stream overwrote primary");
    secondary->stream_window_open_ = false;
    Check(!Session::FrameForStream(connection, "Display2"), "closed window still receives frames");
    connection->display_frames_.erase(1);
    connection->selected_display_ = 1;
    Check(Session::FrameForStream(connection, "Display2") == connection &&
          !Session::FrameForStream(connection, "Display1"), "old primary overwrote newly selected display");
    Check(second->front_frame_->at(0) == 0x22, "in-flight callback lost its buffer on window close");

    CaptureStreamSchedule schedule;
    const auto start = CaptureStreamSchedule::Clock::time_point{} + 1s;
    for (int i = 0; i < 120; ++i) {
      for (const auto* stream : {"Display1", "Display2"}) {
        const auto decision = schedule.Admit(stream, start + i * 16666667ns, 60, false);
        Check(decision.send && decision.keyframe == (i == 0), "monitors share cadence or force each other's keyframe");
      }
    }
    Check(!schedule.Admit("Display1", start + 119 * 16666667ns + 1ms, 60, false).send, "duplicate frame escaped rate limit");
    schedule.Forget("Display2");
    Check(schedule.Admit("Display2", start + 2s, 60, false).keyframe, "reopened output lacks keyframe");
    Check(!schedule.Admit("Display1", start + 2s, 60, false).keyframe, "other output lost its cadence");
    Check(schedule.Admit("Display1", start + 2s + 1ms, 60, true).keyframe, "secure desktop handoff lacks keyframe");
    schedule.Reset();
    Check(schedule.Admit("Display1", start + 3s, 60, false).keyframe &&
          schedule.Admit("Display2", start + 3s, 60, false).keyframe, "restart did not reset all streams");

    RemoteAction action{}, parsed{};
    action.type = ControlType::mouse; action.m = {200, 300, 0, MouseFlag::move};
    Check(parsed.from_json(action.to_json()) && parsed.pointer_display == -1, "legacy mouse changed");
    action.pointer_display = 2;
    Check(parsed.from_json(action.to_json()) && parsed.pointer_display == 2, "mouse screen lost");
    auto mouse = nlohmann::json::parse(action.to_json());
    for (const auto& value : {nlohmann::json(-1), nlohmann::json(32), nlohmann::json(1.5), nlohmann::json(UINT64_MAX), nlohmann::json("2")}) {
      mouse["mouse"]["display"] = value;
      Check(!parsed.from_json(mouse.dump()), "invalid mouse display accepted");
    }
    action.pointer_display = -1;
    Check(parsed.from_json(action.to_json()) && parsed.pointer_display == -1, "legacy mouse retained previous screen");
    auto host = MakeHostInformation("host", {}, false);
    host.i.supports_multiple_displays = true;
    Check(parsed.from_json(host.to_json()) && parsed.i.supports_multiple_displays, "multi-display capability lost");
    FreeRemoteAction(parsed);
    auto legacy = nlohmann::json::parse(host.to_json());
    legacy["host_info"].erase("supports_multiple_displays");
    Check(parsed.from_json(legacy.dump()) && !parsed.i.supports_multiple_displays, "legacy host falsely advertises multi-display");
    FreeRemoteAction(parsed); FreeRemoteAction(host);
    std::cout << "Multi-display protocol, isolation, resource bounds and cadence passed\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
  }
}
