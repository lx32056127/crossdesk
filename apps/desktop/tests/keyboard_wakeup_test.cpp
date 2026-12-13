#include "features/input/captured_keyboard_queue.h"
#include "features/input/pending_key_releases.h"
#include "features/input/remote_input_dispatcher.h"
#include <atomic>
#include <future>
#include <condition_variable>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace crossdesk;
using namespace std::chrono_literals;
namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

RemoteAction KeyEvent(int code, bool down) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k = {static_cast<size_t>(code), 0x1D, code == 0xA3,
              down ? KeyFlag::key_down : KeyFlag::key_up};
  return action;
}

void CheckReleaseBarrier(bool heartbeat) {
  constexpr int ctrl = 0xA3, shift = 0xA0;
  PendingKeyReleases pending;
  PressedKeys held;
  std::vector<int> injected;
  int repairs = 0, resets = 0;
  RemoteInputDispatcher dispatcher(
      [&](const std::string& id, const RemoteAction& action) {
        const bool snapshot = action.type == ControlType::keyboard_state;
        const int code = snapshot ? ctrl : static_cast<int>(action.k.key_value);
        const bool down = !snapshot && action.k.flag == KeyFlag::key_down;
        const bool fail = !down && code == ctrl && repairs == 0;
        pending.Record(id, held, {code, down, 0x1D, code == ctrl},
                       fail ? KeyInjection::rejected : KeyInjection::applied);
        if (fail) return InputOutcome::failed;
        injected.push_back(down ? code : -code);
        return InputOutcome::applied;
      },
      [&](const std::string&) { ++resets; return InputOutcome::applied; }, {}, {}, {},
      [&](const std::string& id) {
        const bool ok = pending.ReleaseController(id, [&](const KeyboardKey& key) {
          if (++repairs == 1) return false;  // Exercise scheduled retry too.
          injected.push_back(key.extended && key.scan_code == 0x1D ? -key.key_code : 0);
          return true;
        });
        return ok ? InputOutcome::applied : InputOutcome::failed;
      });
  dispatcher.Connect("one");
  dispatcher.Push("one", KeyEvent(shift, true));
  dispatcher.Push("one", KeyEvent(ctrl, true));
  auto release = KeyEvent(ctrl, false);
  if (heartbeat) {
    release = {};
    release.type = ControlType::keyboard_state;
    release.ks.pressed_count = 1;
    release.ks.pressed_keys[0] = {shift, 0x1D, false};
  }
  dispatcher.Push("one", release);
  dispatcher.Push("one", KeyEvent('A', true));
  dispatcher.Push("one", KeyEvent('A', false));
  dispatcher.Push("one", KeyEvent(ctrl, true));
  dispatcher.Push("one", KeyEvent(ctrl, false));
  dispatcher.WaitIdle();
  Check(injected == std::vector<int>{shift, ctrl, -ctrl, 'A', -'A', ctrl, -ctrl},
        "failed Ctrl up escaped ordering or released another held key");
  Check(repairs == 2 && resets == 0 && held.size() == 1 && held.count(shift) &&
        pending.Empty() && !dispatcher.HasPendingReleases(), "targeted repair did not settle");
}

void CheckReconnect() {
  std::promise<void> repairing, proceed;
  auto resume = proceed.get_future();
  std::vector<int> events;
  RemoteInputDispatcher dispatcher(
      [&](const std::string&, const RemoteAction& action) {
        if (action.k.flag == KeyFlag::key_up) return InputOutcome::failed;
        events.push_back(static_cast<int>(action.k.key_value));
        return InputOutcome::applied;
      },
      [&](const std::string&) { events.push_back(0); return InputOutcome::applied; },
      {}, {}, {}, [&](const std::string&) {
        repairing.set_value();
        resume.wait();
        return InputOutcome::applied;
      });
  dispatcher.Connect("one");
  dispatcher.Push("one", KeyEvent('A', true));
  dispatcher.Push("one", KeyEvent('A', false));
  const bool entered = repairing.get_future().wait_for(2s) == std::future_status::ready;
  dispatcher.Push("one", KeyEvent('B', true));
  RemoteAction state{};
  state.type = ControlType::keyboard_state;
  state.ks.seq = 42;
  dispatcher.Push("one", state);
  const bool live = dispatcher.HasRecentKeyboardState("one", 41, 2500ms) &&
                    !dispatcher.HasRecentKeyboardState("one", 42, 2500ms) &&
                    !dispatcher.HasRecentKeyboardState("other", 41, 2500ms);
  dispatcher.Disconnect("one");
  dispatcher.Connect("one");
  dispatcher.Push("one", KeyEvent('A', true));
  proceed.set_value();
  dispatcher.WaitIdle();
  Check(live && !dispatcher.HasRecentKeyboardState("one", 41, 2500ms),
        "blocked heartbeat was missed or leaked into a new session");
  Check(entered && events == std::vector<int>{'A', 0, 'A'},
        "in-flight repair lost disconnect cleanup or leaked input into a new session");
}

void CheckBacklog() {
  std::promise<void> entered, resume;
  auto ready = resume.get_future();
  int moves = 0;
  std::vector<int> keys;
  RemoteInputDispatcher dispatcher(
      [&](const std::string&, const RemoteAction& action) {
        if (action.type == ControlType::mouse) {
          if (++moves == 1) { entered.set_value(); ready.wait(); }
        } else {
          keys.push_back(action.k.flag == KeyFlag::key_down ? 1 : -1);
        }
        return InputOutcome::applied;
      }, [](const std::string&) { return InputOutcome::applied; });
  dispatcher.Connect("one");
  RemoteAction move{};
  move.type = ControlType::mouse;
  move.m.relative = true;
  move.m.flag = MouseFlag::move;
  dispatcher.Push("one", move);
  entered.get_future().wait();
  constexpr auto limit = RemoteInputDispatcher::kMaxPendingPerController;
  for (size_t i = 0; i < limit; ++i) dispatcher.Push("one", move);
  const auto press = dispatcher.Push("one", KeyEvent('A', true));
  const auto extra_motion = dispatcher.Push("one", move);
  const auto release = dispatcher.Push("one", KeyEvent('A', false));
  resume.set_value();
  dispatcher.WaitIdle();
  Check(press == RemoteInputDispatcher::Result::queued && release == press &&
        extra_motion == RemoteInputDispatcher::Result::rejected &&
        moves == limit + 1 && keys == std::vector<int>{1, -1},
        "a full motion queue lost a key edge or a relative delta");
}

void CheckInterleavedRepeat() {
  std::promise<void> entered, resume;
  auto ready = resume.get_future();
  std::vector<int> delivered;
  RemoteInputDispatcher dispatcher(
      [&](const std::string&, const RemoteAction& action) {
        if (delivered.empty()) { entered.set_value(); ready.wait(); }
        delivered.push_back(action.type == ControlType::mouse ? 0 :
                            action.k.flag == KeyFlag::key_down ? 1 : -1);
        return InputOutcome::applied;
      }, [](const std::string&) { return InputOutcome::applied; });
  dispatcher.Connect("one");
  RemoteAction move{};
  move.type = ControlType::mouse;
  move.m.relative = true;
  move.m.flag = MouseFlag::move;
  dispatcher.Push("one", move);
  entered.get_future().wait();
  for (int i = 0; i < 3; ++i) {
    dispatcher.Push("one", KeyEvent(0x08, true));
    dispatcher.Push("one", move);
  }
  dispatcher.Push("one", KeyEvent(0x08, false));
  dispatcher.Push("one", KeyEvent(0x08, true));
  dispatcher.Push("one", KeyEvent(0x08, false));
  std::this_thread::sleep_for(kMaxQueuedKeyRepeatAge + 20ms);
  resume.set_value();
  dispatcher.WaitIdle();
  Check(delivered == std::vector<int>({0, 1, 0, 0, 0, -1, 1, -1}),
        "motion hid expired repeats or a separate Backspace tap was dropped");
}

void CheckInvalidPackets() {
  int calls = 0;
  RemoteInputDispatcher dispatcher(
      [&](const std::string&, const RemoteAction&) { ++calls; return InputOutcome::applied; },
      [](const std::string&) { return InputOutcome::applied; });
  dispatcher.Connect("one");
  auto packet = KeyEvent(kUnicodePacket, false);
  RemoteAction state{};
  state.type = ControlType::keyboard_state;
  state.ks.pressed_count = 1;
  for (const uint32_t invalid : {0u, 0x10000u}) {
    packet.k.scan_code = invalid;
    state.ks.pressed_keys[0] = {kUnicodePacket, invalid, false};
    Check(dispatcher.Push("one", packet) == RemoteInputDispatcher::Result::rejected &&
          dispatcher.Push("one", state) == RemoteInputDispatcher::Result::rejected,
          "invalid Unicode packet or snapshot entered the retry queue");
  }
  dispatcher.Push("one", KeyEvent('A', true));
  dispatcher.Push("one", KeyEvent('A', false));
  dispatcher.WaitIdle();
  Check(calls == 2 && !dispatcher.HasPendingReleases(), "invalid packet blocked typing");
}

void CheckStateRecovery() {
  PressedKeys held;
  PendingKeyReleases pending;
  const KeyboardInput down{'A', true, 30, false}, up{'A', false, 30, false};
  pending.Record("old", held, up, KeyInjection::rejected);
  Check(pending.Empty(), "orphan release entered permanent retry");
  pending.Record("old", held, down, KeyInjection::rejected);
  Check(held.empty(), "definite rejection recorded as a press");
  pending.Record("old", held, down, KeyInjection::uncertain);
  Check(ReconcileKeyboardState(held, {{'A', {'A', 30, false}}}).empty(),
        "a lost service reply would cause a duplicate down");
  Check(ReconcileKeyboardState(held, {}).size() == 1, "unconfirmed down lost cleanup");
  pending.Record("old", held, up, KeyInjection::uncertain);
  Check(held.empty() && pending.Contains("old"), "unconfirmed release lost retry");
  pending.Record("new", held, down, KeyInjection::applied);
  int releases = 0;
  pending.RetryAll([&](const KeyboardKey&) { ++releases; return true; });
  Check(pending.Empty() && releases == 0 && held.count('A'), "stale release hit another controller");
  pending.Record("new", held, up, KeyInjection::applied);
  for (bool extended : {false, true})
    pending.Record("new", held, {0x0D, true, 0x1C, extended}, KeyInjection::applied);
  pending.Record("new", held, {0x0D, false, 0x1C, false}, KeyInjection::applied);
  auto cleanup = ReconcileKeyboardState(held, {});
  Check(cleanup.size() == 1 && cleanup[0].key_code == 0x0D && cleanup[0].extended &&
        !cleanup[0].is_down, "keypad Enter lost its independent release");
  for (int vk : {0x0D, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2D, 0x2E}) {
    held.clear();
    for (bool extended : {true, false})
      pending.Record("one", held, {vk, true, 0x4B, extended}, KeyInjection::applied);
    Check(held.size() == 2, "dedicated and numpad keys collided");
    pending.Record("one", held, {vk, false, 0x4B, true}, KeyInjection::rejected);
    Check(pending.ReleaseController("one", [=](const KeyboardKey& key) {
      return key.key_code == vk && key.extended && key.scan_code == 0x4B;
    }) && held.size() == 1 && !held.begin()->second.extended,
        "repair released the wrong physical key");
  }
}
}  // namespace
int main() {
  try {
    CapturedKeyboardQueue queue;
    const auto now = CapturedKeyboardQueue::Clock::time_point{} + 1s;
    Check(queue.Push({0x11, true, 29, false}, now), "first press did not request a wake");
    Check(!queue.Push({0x43, true, 46, false}, now + 1ms), "burst queued redundant wakes");
    Check(!queue.Push({0x43, false, 46, false}, now + 2ms), "release queued redundant wake");
    Check(!queue.Push({0x11, false, 29, false}, now + 3ms), "modifier release queued redundant wake");
    auto batch = queue.Drain();
    Check(batch.events.size() == 4 && batch.oldest_at == now && !batch.resync, "keyboard edges or queue timestamp lost");
    Check(batch.events[0].key_code == 0x11 && batch.events[1].is_down && !batch.events[2].is_down &&
          !batch.events[3].is_down, "Ctrl+C ordering changed");
    Check(queue.Drain().events.empty(), "posted wake replayed a timer-drained event");
    Check(queue.Push({0x41, true, 30, false}), "drained queue failed to rearm wake");
    queue.Clear();  // Focus switches synchronously revoke old input.
    Check(queue.Drain().events.empty(), "old window's key escaped focus clear");
    Check(queue.Push({0x42, true, 48, false}), "new window could not wake");
    Check(queue.Drain().events.front().key_code == 0x42, "old window's key replaced new input");
    queue.Clear();
    for (int i = 0; i < 30; ++i) queue.Push({0x08, true, 14, false}, now + i * 30ms);
    queue.Push({0x08, false, 14, false}, now + 900ms);
    batch = queue.Drain(now + 1200ms);
    Check(batch.events.size() == 2 && batch.events.front().is_down && !batch.events.back().is_down,
          "stalled UI replayed stale repeats or dropped the real key edges");
    for (int i = 0; i < 4; ++i) queue.Push({0x08, true, 14, false}, now + i * 30ms);
    queue.Push({0x08, false, 14, false}, now + 100ms);
    Check(queue.Drain(now + 110ms).events.size() == 5, "normal Backspace repeat was suppressed");
    for (int i = 0; i < 200; ++i) {
      queue.Push({'A', true, 30, false}, now);
      queue.Push({'A', false, 30, false}, now);
    }
    Check(queue.Drain(now + 1s).events.size() == 400, "separate rapid taps became repeats");
    unsigned wakes = 0;
    for (int i = 0; i < 520; ++i) wakes += queue.Push({0x41, true, 30, false});
    Check(!queue.Push({0x41, false, 30, false}), "overflow release created a wake storm");
    batch = queue.Drain();
    Check(wakes == 1 && batch.resync && batch.events.empty() && batch.pressed.empty(),
          "overflow lost authoritative release state");
    Check(queue.Push({0x42, false, 48, false}), "overflow drain failed to rearm");
    queue.Clear();

    // Producer may arrive while a consumer drains: every empty transition must
    // wake again, and a trailing release must not remain stranded in the queue.
    std::mutex mutex; std::condition_variable condition;
    bool pending = false; std::atomic<bool> done{false};
    std::thread producer([&] {
      for (int i = 0; i < 4000; ++i) {
        if (queue.Push({0x41, (i % 2) == 0, 30, false})) {
          std::lock_guard lock(mutex); pending = true; condition.notify_one();
        }
        if (i % 32 == 0) std::this_thread::yield();
      }
      done = true; condition.notify_one();
    });
    bool held = false;
    auto consume = [&](const auto& inputs) {
      if (inputs.resync) held = inputs.pressed.count(0x41) != 0;
      else for (const auto& input : inputs.events) held = input.is_down;
    };
    while (!done || pending) {
      std::unique_lock lock(mutex);
      condition.wait_for(lock, 1s, [&] { return pending || done.load(); });
      pending = false; lock.unlock(); consume(queue.Drain());
    }
    producer.join(); consume(queue.Drain());
    Check(!held, "concurrent wake/drain stranded key release");
    queue.Clear({{'W', {'W', 0x11, false}}});
    queue.Push({'W', true, 0x11, false}, now);
    queue.Push({'W', false, 0x11, false}, now + 1ms);
    batch = queue.Drain(now + 1s);
    Check(batch.events.size() == 1 && !batch.events.front().is_down,
          "old repeat of an inherited window press was replayed");
    for (int i = 0; i < 2; ++i) queue.Push({kUnicodePacket, true, 0x4E2D, false}, now);
    Check(queue.Drain(now + 1s).events.size() == 2, "Unicode text was treated as auto-repeat");
    CheckInvalidPackets();
    CheckStateRecovery();
    CheckReleaseBarrier(false);
    CheckReleaseBarrier(true);
    CheckBacklog();
    CheckInterleavedRepeat();
    CheckReconnect();
    std::cout << "Keyboard wake, repeats, focus, overflow, retries, heartbeat and reconnect passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
