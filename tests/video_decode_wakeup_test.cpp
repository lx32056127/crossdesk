#include "rtp_video_receiver.h"
#include "rtp_packetizer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "fir.h"
#include "nack.h"

using namespace std::chrono_literals;
namespace {
using minirtc::rtp::PAYLOAD_TYPE;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
struct Receiver {
  using Clock = std::chrono::steady_clock;
  std::mutex mutex;
  std::condition_variable cv;
  bool capacity = false, hold_check = false, release_check = false, corrupt = false;
  unsigned checks = 0, frames = 0;
  unsigned fir_requests = 0;
  std::vector<uint16_t> nack_ids;
  uint16_t rtx_sequence = 0;
  Clock::time_point delivered;
  std::vector<uint8_t> frame_labels;
  std::atomic<int64_t> test_time_ms{10000};
  const PAYLOAD_TYPE payload_type;
  std::unique_ptr<minirtc::RtpPacketizer> packetizer;
  minirtc::RtpVideoReceiver receiver;
  uint32_t timestamp = 0;
  std::vector<uint8_t> source;

  explicit Receiver(bool control_time = false, PAYLOAD_TYPE codec = PAYLOAD_TYPE::H265)
      : payload_type(codec),
        packetizer(minirtc::RtpPacketizer::Create(codec, 42)),
        receiver(control_time ? std::make_shared<minirtc::SystemClock>(
                                    [this] { return test_time_ms.load() * 1000000; },
                                    [] { return int64_t{0}; })
                              : std::make_shared<minirtc::SystemClock>()) {
    // Synthetic Annex B access units exercise the native RTP assemblers.
    source = {0, 0, 0, 1, 19 << 1, 1, 0x80};
    source.resize(4096, 0x45);
    receiver.SetMediaConfig(42, 43, codec);
    receiver.SetSendDataFunc([this](const char* data, size_t size) {
      using minirtc::webrtc::rtcp::Fir;
      using minirtc::webrtc::rtcp::Nack;
      if (size >= 2 && uint8_t(data[1]) == Fir::kPacketType &&
          (uint8_t(data[0]) & 0x1f) == Fir::kFeedbackMessageType) {
        std::lock_guard lock(mutex);
        ++fir_requests;
        cv.notify_all();
      } else if (size >= 2 && uint8_t(data[1]) == Nack::kPacketType &&
                 (uint8_t(data[0]) & 0x1f) == Nack::kFeedbackMessageType) {
        minirtc::RtcpCommonHeader header;
        Nack nack;
        std::lock_guard lock(mutex);
        if (!header.Parse(reinterpret_cast<const uint8_t*>(data), size) ||
            !nack.Parse(header)) {
          corrupt = true;
        } else {
          const auto& ids = nack.packet_ids();
          nack_ids.insert(nack_ids.end(), ids.begin(), ids.end());
        }
      }
      return 0;
    });
    receiver.SetFrameAdmissionFunc([this, control_time](bool keyframe) {
      std::unique_lock lock(mutex);
      if (!control_time) corrupt |= !keyframe;
      const bool allowed = capacity;
      ++checks; cv.notify_all();
      if (hold_check && !allowed) cv.wait_for(lock, 1s, [&] { return release_check; });
      return allowed;
    });
    receiver.SetOnReceiveCompleteFrame([this, control_time](std::unique_ptr<minirtc::ReceivedFrame> frame) {
      std::lock_guard lock(mutex);
      // HEVC prepends an AUD, while the native H.264 transport uses a
      // one-byte wrapper around the Annex B bitstream.
      const size_t prefix_size = payload_type == PAYLOAD_TYPE::H264 ? 1 : 7;
      if (!capacity || frame->Size() != source.size() + prefix_size) {
        corrupt = true;
      } else if (control_time) {
        frame_labels.push_back(frame->Buffer()[frame->Size() - 1]);
      } else {
        corrupt |= std::memcmp(frame->Buffer() + prefix_size, source.data(), source.size()) != 0;
      }
      ++frames; delivered = Clock::now(); cv.notify_all();
    });
    receiver.Start();
  }
  ~Receiver() {
    { std::lock_guard lock(mutex); release_check = true; cv.notify_all(); }
    receiver.StopRtcp(); receiver.Stop();
  }
  auto Packets(bool keyframe = true, uint8_t label = 0x45) {
    auto payload = source;
    if (payload_type == PAYLOAD_TYPE::H264) {
      payload[4] = keyframe ? 0x65 : 0x41;
    } else {
      payload[4] = keyframe ? 19 << 1 : 1 << 1;
    }
    payload.back() = label;
    return packetizer->Build(payload.data(), payload.size(), timestamp += 3000, false);
  }
  void Send(bool keyframe = true, uint8_t label = 0x45) {
    auto packets = Packets(keyframe, label);
    for (auto& packet : packets) receiver.InsertRtpPacket(*packet);
  }
  void SendRtx(const minirtc::RtpPacket& original) {
    minirtc::webrtc::RtpPacketToSend rtx;
    Check(rtx.Build(original.Buffer().data(), original.Size()), "RTX source");
    rtx.SetSsrc(43);
    rtx.SetPayloadType(minirtc::rtp::VideoRtxPayloadType(payload_type));
    rtx.SetSequenceNumber(++rtx_sequence);
    rtx.set_retransmitted_sequence_number(original.SequenceNumber());
    Check(rtx.BuildRtxPacket(), "RTX packetization failed");
    receiver.InsertRtpPacket(rtx);
  }
  // Only after Stop() joins the worker: run one receive tick at a fixed time.
  void ProcessOnce() { static_cast<minirtc::ThreadBase&>(receiver).Process(); }
  auto SendWithMissingFragment(bool keyframe, uint8_t label) {
    auto packets = Packets(keyframe, label);
    Check(packets.size() > 3, "RTP packetization did not fragment");
    for (size_t i = 0; i < packets.size(); ++i) {
      if (i != 2) receiver.InsertRtpPacket(*packets[i]);
    }
    return std::move(packets[2]);
  }
  void AwaitCheck(unsigned previous) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return checks > previous; }), "complete HEVC frame never reached admission");
  }
  void AwaitFrame(unsigned target) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return frames >= target; }), "complete frame was not delivered");
    Check(frames == target && !corrupt, "frame was duplicated, corrupted or delivered without capacity");
  }
  void AwaitLabels(std::initializer_list<uint8_t> expected, const char* message) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return frames >= expected.size(); }), message);
    Check(!corrupt && std::equal(frame_labels.begin(), frame_labels.end(),
                                expected.begin(), expected.end()), message);
  }
  void AwaitKeyframeRequest(unsigned expected_frames, const char* message) {
    std::unique_lock lock(mutex);
    Check(cv.wait_for(lock, 1s, [&] { return fir_requests || frames > expected_frames; }), message);
    Check(fir_requests == 1 && frames == expected_frames, message);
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

void CheckStartupSkipsDamagedKeyframe(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  auto missing = test.SendWithMissingFragment(true, 1);
  test.Send(false, 2);
  test.Send(true, 3);
  test.AwaitLabels({3}, "complete startup keyframe waited behind a damaged frame");
  test.receiver.InsertRtpPacket(*missing);
  test.Send(false, 4);
  test.AwaitLabels({3, 4}, "late repair resurrected old video after synchronization");
}

void CheckKeyframeSkipsMissingWholeFrame(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  test.timestamp = UINT32_MAX - 6000;
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.Send(true, 1);
  test.AwaitLabels({1}, "missing initial keyframe");
  auto lost = test.Packets(false, 2);
  test.Send(true, 3);
  test.AwaitLabels({1, 3}, "complete keyframe waited for packets from an older frame");
  for (auto& packet : lost) test.receiver.InsertRtpPacket(*packet);
  test.Send(false, 4);
  test.AwaitLabels({1, 3, 4}, "old NACKs or late packets blocked the new chain");
}

void CheckLongStreamAfterDiscard(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.timestamp = 0xc0000000u;
  test.Send(true, 1);
  test.AwaitLabels({1}, "missing initial keyframe");
  auto missing = test.SendWithMissingFragment(false, 2);
  const auto discarded = test.timestamp;
  test.Send(true, 3);
  test.AwaitLabels({1, 3}, "keyframe did not supersede damaged delta");
  test.receiver.InsertRtpPacket(*missing);

  // Advance in steps smaller than half the RTP range, crossing zero and
  // then the 6h37m boundary relative to the abandoned frame. Packets() adds 3000.
  test.timestamp = discarded + (1u << 30) - 3000;
  test.Send(false, 4);
  test.AwaitLabels({1, 3, 4}, "late repair or RTP wrap broke the new chain");
  test.timestamp = discarded + (1u << 31) - 4500;
  test.Send(false, 5);
  test.AwaitLabels({1, 3, 4, 5}, "frame before the half-range boundary was lost");
  test.Send(false, 6);
  test.AwaitLabels({1, 3, 4, 5, 6}, "old discard blocked fresh video after half an RTP cycle");
  test.Send(true, 7);
  test.AwaitLabels({1, 3, 4, 5, 6, 7}, "keyframe blocked after half an RTP cycle");
}

void CheckMediaStallRecovery(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  auto original = test.Packets(true, 1);
  for (auto& packet : original) test.receiver.InsertRtpPacket(*packet);
  test.AwaitLabels({1}, "missing initial keyframe");

  // Simulate a clock discontinuity: newer sequence numbers, but the entire
  // stream (including IDRs) now looks old before it reaches the assembler.
  test.timestamp += 1u << 31;
  for (int i = 0; i < 9; ++i) {
    test.test_time_ms += 250;
    test.Send(i == 3, 2);
  }
  test.AwaitKeyframeRequest(1, "advancing media blocked before assembly did not trigger FIR");
  // A late copy from the previous clock would look new after rebasing. Only
  // the requested synchronization frame may start the new reference chain.
  for (auto& packet : original) test.receiver.InsertRtpPacket(*packet);
  test.Send(false, 3);
  test.Send(true, 4);
  test.AwaitLabels({1, 4}, "recovery admitted an old IDR or did not resume on the new one");
  test.test_time_ms += 3000;
  for (auto& packet : original) test.receiver.InsertRtpPacket(*packet);
  test.Send(false, 5);
  test.AwaitLabels({1, 4, 5}, "video did not stay synchronized after stall recovery");
  std::lock_guard lock(test.mutex);
  Check(test.fir_requests == 1, "stall FIR repeated during cooldown or after recovery");
}

void CheckRebasedNacks(PAYLOAD_TYPE codec, bool late_rtx) {
  Receiver test(true, codec);
  test.receiver.Stop();
  test.capacity = true;
  auto original = test.Packets(true, 1);
  for (auto& packet : original) test.receiver.InsertRtpPacket(*packet);
  test.ProcessOnce();
  test.timestamp += 1u << 31;
  for (int i = 0; i < 9; ++i) {
    test.test_time_ms += 250;
    auto packets = test.Packets(false, 2);
    for (auto& packet : packets) {
      test.receiver.InsertRtpPacket(*packet);
      // The worker can wake while the final rejected frame is still arriving.
      if (late_rtx && packet == packets.front()) test.ProcessOnce();
    }
  }
  test.ProcessOnce();
  Check(test.fir_requests == 1, "missing rebase request");
  if (late_rtx) test.SendRtx(*original.front());
  auto keyframe = test.Packets(true, 3);
  for (size_t i = 1; i < keyframe.size(); ++i) test.receiver.InsertRtpPacket(*keyframe[i]);
  test.test_time_ms += 20;
  test.ProcessOnce();
  Check(test.nack_ids == std::vector<uint16_t>{keyframe.front()->SequenceNumber()},
        "rebase must NACK only the missing first IDR packet");
  test.SendRtx(*keyframe.front());
  test.ProcessOnce();
  test.AwaitLabels({1, 3}, "RTX failed to complete the first IDR after rebase");
}

void CheckSlowStreamRestart(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  test.receiver.Stop();
  test.capacity = true;
  test.timestamp = 900000;
  auto original = test.Packets(true, 1);
  uint16_t seq = 30000;
  for (auto& packet : original) {
    packet->UpdateSequenceNumber(seq++);
    test.receiver.InsertRtpPacket(*packet);
  }
  test.ProcessOnce();
  // Same SSRC resumes at 1 fps, with both sequence and timestamp reset.
  test.test_time_ms += 60000;
  test.timestamp = 0;
  for (int i = 0; i < 3; ++i) {
    test.test_time_ms += 1000;
    test.Send(false, 2);
    test.ProcessOnce();
    Check(test.fir_requests == (i == 2 ? 1u : 0u), "missed or premature FIR after low-rate restart");
  }
  test.test_time_ms += 500;
  for (auto& packet : original) test.SendRtx(*packet);
  test.ProcessOnce();
  Check(test.frames == 1, "old RTX IDR entered the restarted sequence space");
  test.Send(false, 3);
  test.ProcessOnce();
  Check(test.fir_requests == 1, "media stall bypassed FIR cooldown");
  test.test_time_ms += 60000;
  test.ProcessOnce();
  Check(test.fir_requests == 1, "stopped media triggered a periodic FIR");
  test.Send(false, 4);
  test.ProcessOnce();
  Check(test.fir_requests == 2, "resumed media did not restart FIR recovery");
  test.Send(true, 5);
  test.ProcessOnce();
  test.AwaitLabels({1, 5}, "slow stream did not recover on IDR");
}

void CheckUnassembledMedia() {
  Receiver test(true, PAYLOAD_TYPE::H265);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.Send(true, 1);
  test.AwaitLabels({1}, "missing initial keyframe");
  // Malformed HEVC NAL headers are rejected before a pending frame exists.
  // These timestamps are valid: requesting an IDR must not reset their floor.
  for (int i = 0; i < 9; ++i) {
    test.test_time_ms += 250;
    auto packets = test.Packets(false, 2);
    for (auto& packet : packets) {
      auto wire = packet->Buffer();
      wire[packet->HeaderSize()] |= 0x80;
      minirtc::RtpPacket invalid;
      Check(invalid.Build(wire.data(), wire.size()), "invalid test RTP header");
      test.receiver.InsertRtpPacket(invalid);
    }
  }
  test.AwaitKeyframeRequest(1, "pre-assembly rejection without stale timestamps missed FIR");
  test.Send(true, 3);
  test.AwaitLabels({1, 3}, "valid IDR failed after pre-assembly rejection");
}

void CheckIdleAndRepairs(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.receiver.Stop();
  test.timestamp = 90000;
  auto original = test.Packets(true, 1);
  for (auto& packet : original) test.receiver.InsertRtpPacket(*packet);
  test.ProcessOnce();
  test.AwaitLabels({1}, "missing initial keyframe");
  auto old = minirtc::RtpPacketizer::Create(codec, 42);
  test.test_time_ms += 60000;
  for (int i = 0; i < 12; ++i) {
    test.test_time_ms += 250;
    auto padding = test.packetizer->BuildPadding(128, test.timestamp + i * 3000, false);
    for (auto& packet : padding) test.receiver.InsertRtpPacket(*packet);
    test.receiver.InsertRtpPacket(*original.back());
    auto late = old->Build(test.source.data(), test.source.size(), i * 3000, false);
    test.SendRtx(*late.back());
    test.ProcessOnce();
    Check(test.fir_requests == 0, "idle desktop, padding or late repairs triggered FIR");
  }
  test.test_time_ms += 60000;
  test.Send(false, 2);
  test.ProcessOnce();
  test.AwaitLabels({1, 2}, "idle desktop or late repairs broke a valid reference chain");
}

void CheckStartupDeltaRequestsKeyframe(PAYLOAD_TYPE codec) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.Send(false, 1);
  test.AwaitKeyframeRequest(0, "startup delta reached decoder before a keyframe");
  test.Send(true, 2);
  test.Send(false, 3);
  test.AwaitLabels({2, 3}, "receiver did not synchronize after startup FIR");
}

void CheckDeltaRepair(PAYLOAD_TYPE codec, bool stale) {
  Receiver test(true, codec);
  { std::lock_guard lock(test.mutex); test.capacity = true; }
  test.Send(true, 1);
  test.AwaitLabels({1}, "missing initial keyframe");
  auto missing = test.SendWithMissingFragment(false, 2);
  test.Send(false, 3);
  test.Send(false, 4);
  test.test_time_ms += stale ? 250 : 40;
  test.receiver.InsertRtpPacket(*missing);
  if (stale) {
    test.AwaitKeyframeRequest(1, "late repair replayed the old delta backlog");
    test.Send(true, 5);
    test.Send(false, 6);
    test.AwaitLabels({1, 5, 6}, "recovery did not resume at the new keyframe");
  } else {
    test.AwaitLabels({1, 2, 3, 4}, "fast repair did not preserve the delta chain");
    std::lock_guard lock(test.mutex);
    Check(test.fir_requests == 0, "fast repair requested an unnecessary keyframe");
  }
}
}
int main() {
  try {
    for (auto codec : {PAYLOAD_TYPE::H264, PAYLOAD_TYPE::H265}) {
      CheckStartupSkipsDamagedKeyframe(codec);
      CheckKeyframeSkipsMissingWholeFrame(codec);
      CheckLongStreamAfterDiscard(codec);
      CheckIdleAndRepairs(codec);
      CheckMediaStallRecovery(codec);
      CheckRebasedNacks(codec, true);
      CheckRebasedNacks(codec, false);
      CheckSlowStreamRestart(codec);
      CheckStartupDeltaRequestsKeyframe(codec);
      CheckDeltaRepair(codec, false);
      CheckDeltaRepair(codec, true);
    }
    CheckUnassembledMedia();
    std::cout << "H.264/H.265 startup, RTP wrap, half-range, idle, media stall and repair recovery passed\n";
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
