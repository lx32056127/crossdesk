#include <file_transfer_core.h>
#include <iostream>
#include <stdexcept>

using namespace crossdesk;
using namespace crossdesk::file_transfer;
using namespace std::chrono_literals;
namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
struct Temp {
  std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("crossdesk-flow-" + std::to_string(Session::Clock::now().time_since_epoch().count()));
  Temp() { Check(std::filesystem::create_directory(path), "temporary directory collision"); }
  ~Temp() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
}
int main() {
  try {
    Temp temp;
    std::string content(8 * 1024 * 1024 + 137, '\0');
    for (size_t i = 0; i < content.size(); ++i) content[i] = char((i * 17 + i / 257) % 251);
    const auto source = temp.path / "source.bin";
    { std::ofstream output(source, std::ios::binary); output << content; }
    auto now = Session::Clock::now();
    Session *sending = nullptr, *receiving = nullptr;
    uint64_t payload = 0;
    int controls = 0;
    std::string old_pause;
    ReceiveState last;
    Session receiver([&](const char*, const char* data, size_t size) {
      sending->Ack(data, size, now); return 0;
    }, {}, {}, [&](const ReceiveState& progress) { last = progress; });
    receiving = &receiver; receiver.SetDirectory(temp.path / "received");
    Options options; options.flow_control = true;
    Session sender([&](const char*, const char* data, size_t size) {
      if (IsFlow(data, size)) {
        ++controls; FlowState state; Check(DecodeFlow(data, size, &state), "invalid flow packet");
        if (state.paused && old_pause.empty()) old_pause.assign(data, size);
      } else {
        FileChunkView chunk; Check(DecodeFileChunk(data, size, &chunk), "invalid data chunk");
        payload += chunk.payload_size;
      }
      receiving->Receive(data, size, now); return 0;
    }, {}, options);
    sending = &sender;
    Check(sender.Start(source, "copied.bin", now, 42), "sender start failed");
    sender.Pump(now);
    Check(payload == kFileChunkSize, "initial chunk missing");
    Check(sender.SetFlow(true, 0, now), "pause rejected");
    for (int i = 0; i < 90; ++i) { now += 1s; sender.Pump(now); receiver.Pump(now); }
    Check(sender.Sending() && sender.Snapshot().paused && last.paused && payload == kFileChunkSize && controls >= 17,
          "pause timed out or transmitted file contents");
    Check(sender.SetFlow(false, 1024 * 1024, now), "resume with rate rejected");
    const auto before = payload;
    for (int i = 0; i < 100; ++i) { now += 10ms; sender.Pump(now); receiver.Pump(now); }
    Check(payload > before && payload - before <= 1024 * 1024 && !last.paused,
          "rate limit exceeded or resume stalled");
    receiver.Receive(old_pause.data(), old_pause.size(), now);
    Check(!last.paused, "reordered pause replaced the newer resume");
    Check(!sender.SetFlow(false, 1, now) && !sender.SetFlow(false, kMaximumFileRate + 1, now),
          "invalid rate accepted");
    // No accumulated multi-second burst after a stalled scheduler.
    const auto prior_stall = payload; now += 10s; sender.Pump(now);
    Check(payload - prior_stall <= kFileChunkSize, "rate limiter released a large burst after a stall");
    for (int i = 0; i < 2000 && sender.Sending(); ++i) { now += 10ms; sender.Pump(now); receiver.Pump(now); }
    Check(sender.Snapshot().status == Status::Completed && last.status == ReceiveStatus::Completed, "resumed transfer failed");
    std::ifstream input(temp.path / "received" / "copied.bin", std::ios::binary);
    Check(std::string(std::istreambuf_iterator<char>(input), {}) == content, "resumed content changed");
    Check(!sender.SetFlow(true, 0, now), "finished transfer remained controllable");
    Check(std::filesystem::exists(source), "original source was removed");

    Check(sender.Start(source, "cancelled.bin", now, 43), "restart failed");
    sender.Pump(now); Check(sender.SetFlow(true, 0, now), "pause before cancel failed");
    sender.Pump(now); Check(sender.CancelSend(), "paused cancel failed");
    Check(last.status == ReceiveStatus::Cancelled && !std::filesystem::exists(temp.path / "received" / "cancelled.bin"),
          "cancelled pause published partial content");
    Check(sender.Start(source, "lost.bin", now, 44), "disconnect test failed");
    sender.Pump(now); sender.SetFlow(true, 0, now); sender.Pump(now);
    sender.Cancel(); receiver.Cancel();
    Check(last.status == ReceiveStatus::Failed && !std::filesystem::exists(temp.path / "received" / "lost.bin"),
          "disconnect retained an active partial file");
    for (const auto& entry : std::filesystem::directory_iterator(temp.path / "received"))
      Check(entry.path().filename() == "copied.bin", "partial staging directory leaked");

    int legacy_controls = 0;
    Session legacy([&](const char*, const char* data, size_t size) { legacy_controls += IsFlow(data, size); return 0; }, {});
    Check(legacy.Start(source, "legacy.bin", now), "legacy start failed");
    Check(!legacy.SetFlow(true, 0, now), "unnegotiated peer accepted pause");
    legacy.Pump(now); legacy.Pump(now + 31s);
    Check(legacy_controls == 0 && legacy.Snapshot().status == Status::Failed, "legacy framing or timeout changed");
    FlowState flow{42, content.size(), 1, 0, true};
    auto packet = EncodeFlow(flow);
    packet[34] = 1;
    Check(!DecodeFlow(packet.data(), packet.size(), &flow), "malformed flow accepted");
    std::cout << "File pause/resume, 90-second keepalive, rate budget, reordering, content, cancellation and legacy compatibility passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
