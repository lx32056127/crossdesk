#include "features/input/captured_keyboard_queue.h"
#include <atomic>
#include <condition_variable>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace crossdesk;
using namespace std::chrono_literals;
namespace { void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); } }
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
    std::cout << "Keyboard wake, ordering, focus clear, overflow and concurrent drain passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
