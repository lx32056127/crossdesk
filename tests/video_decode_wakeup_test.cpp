#include "rtp_video_receiver.h"
#include "rtp_packetizer_h265.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
struct Receiver {
  using Clock = std::chrono::steady_clock;
  std::mutex mutex;
  std::condition_variable cv;
  bool capacity = false, hold_check = false, release_check = false, corrupt = false;
  unsigned checks = 0, frames = 0;
  Clock::time_point delivered;
  minirtc::RtpPacketizerH265 packetizer{42};
  minirtc::RtpVideoReceiver receiver{std::make_shared<minirtc::SystemClock>()};
  uint32_t timestamp = 0;
  std::vector<uint8_t> source;

  Receiver() {
    // An IDR access unit exercises the real HEVC packetizer and assembler.
    source = {0, 0, 0, 1, 19 << 1, 1, 0x80};
    source.resize(4096, 0x45);
    receiver.SetMediaConfig(42, 43, minirtc::rtp::H265);
    receiver.SetSendDataFunc([](const char*, size_t) { return 0; });
    receiver.SetFrameAdmissionFunc([this](bool keyframe) {
      std::unique_lock lock(mutex);
      corrupt |= !keyframe;
      const bool allowed = capacity;
      ++checks; cv.notify_all();
      if (hold_check && !allowed) cv.wait_for(lock, 1s, [&] { return release_check; });
      return allowed;
    });
    receiver.SetOnReceiveCompleteFrame([this](std::unique_ptr<minirtc::ReceivedFrame> frame) {
      std::lock_guard lock(mutex);
      // Packetization prepends a seven-byte Annex B AUD. Content is unchanged.
      corrupt |= !capacity || frame->Size() != source.size() + 7 ||
          std::memcmp(frame->Buffer() + 7, source.data(), source.size()) != 0;
      ++frames; delivered = Clock::now(); cv.notify_all();
    });
    receiver.Start();
  }
  ~Receiver() {
    { std::lock_guard lock(mutex); release_check = true; cv.notify_all(); }
    receiver.StopRtcp(); receiver.Stop();
  }
  auto Packets() { return packetizer.Build(source.data(), source.size(), timestamp += 3000, false); }
  void Send() { auto packets = Packets(); for (auto& packet : packets) receiver.InsertRtpPacket(*packet); }
  void AwaitCheck(unsigned previous) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return checks > previous; }), "complete HEVC frame never reached admission");
  }
  void AwaitFrame(unsigned target) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return frames >= target; }), "complete frame was not delivered");
    Check(frames == target && !corrupt, "frame was duplicated, corrupted or delivered without capacity");
  }
  double Release(bool notify) {
    Clock::time_point start;
    unsigned target;
    {
      std::lock_guard lock(mutex);
      target = frames + 1; start = Clock::now(); capacity = true;
    }
    if (notify) receiver.NotifyDecoderReady();
    AwaitFrame(target);
    std::lock_guard lock(mutex);
    return std::chrono::duration<double, std::milli>(delivered - start).count();
  }
};
double Benchmark(bool notify) {
  Receiver test;
  std::vector<double> samples;
  for (int i = 0; i < 40; ++i) {
    unsigned previous;
    { std::lock_guard lock(test.mutex); test.capacity = false; previous = test.checks; }
    test.Send(); test.AwaitCheck(previous);
    std::this_thread::sleep_for(1ms); // Emulate an in-flight decode releasing capacity.
    samples.push_back(test.Release(notify));
  }
  std::sort(samples.begin(), samples.end());
  return samples[samples.size() / 2];
}
void CheckWakeupRace() {
  Receiver test;
  { std::lock_guard lock(test.mutex); test.hold_check = true; }
  test.Send(); test.AwaitCheck(0);
  {
    std::lock_guard lock(test.mutex);
    test.capacity = true;
  }
  // Wake while the admission callback is still returning its old "full"
  // observation. The later fallback deadline must not replace this wakeup.
  test.receiver.NotifyDecoderReady();
  { std::lock_guard lock(test.mutex); test.release_check = true; test.cv.notify_all(); }
  test.AwaitFrame(1);
}
void CheckIncompleteAndReordered() {
  Receiver test;
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  auto packets = test.Packets();
  Check(packets.size() > 3, "HEVC packetization did not fragment");
  // Keep sequence tracking intact, then repair one missing fragment. Repeated
  // decoder notifications must never promote an incomplete frame.
  test.receiver.InsertRtpPacket(*packets.front());
  for (size_t i = packets.size(); i-- > 2;) test.receiver.InsertRtpPacket(*packets[i]);
  for (int i = 0; i < 5; ++i) {
    test.receiver.NotifyDecoderReady(); std::this_thread::sleep_for(1ms);
  }
  { std::lock_guard lock(test.mutex); Check(test.frames == 0, "incomplete frame escaped recovery"); }
  test.receiver.InsertRtpPacket(*packets[1]);
  test.AwaitFrame(1);
  test.receiver.InsertRtpPacket(*packets[1]);
  test.receiver.NotifyDecoderReady();
  std::this_thread::sleep_for(10ms);
  { std::lock_guard lock(test.mutex); Check(test.frames == 1, "late duplicate resurrected a frame"); }
}
}
int main() {
  try {
    CheckWakeupRace();
    CheckIncompleteAndReordered();
    const double polling = Benchmark(false), notification = Benchmark(true);
    // Timing is reported, not asserted: host scheduling is not a correctness
    // contract. These are capacity-release delays, not end-to-end latency.
    std::cout << "HEVC admission, wakeup race, repair and duplicate isolation passed\n"
              << "Capacity release to delivery P50: polling=" << polling
              << " ms, notification=" << notification << " ms\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
  }
}
