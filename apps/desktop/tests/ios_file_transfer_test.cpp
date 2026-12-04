#include "file_transfer_core.h"
#include <deque>
#include <fstream>
#include <iostream>
#include <stdexcept>

using crossdesk::file_transfer::Session;
using crossdesk::file_transfer::Status;
namespace fs = std::filesystem;
namespace {
void Check(bool result, const char* reason) { if (!result) throw std::runtime_error(reason); }
std::string Read(const fs::path& path) { std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>(input), {}}; }
}
int main() {
  const auto root = fs::temp_directory_path() / ("crossdesk-ios-files-" + std::to_string(Session::Clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root / "Received");
    const auto source = root / "original.bin";
    const std::string payload(8 * 1024 * 1024 + 3, 'i');
    std::ofstream(source, std::ios::binary).write(payload.data(), payload.size());
    std::deque<std::vector<char>> wire;
    size_t sent_bytes = 0;
    bool finished = false;
    Session sender([&](const char*, const char* bytes, size_t length) {
      crossdesk::FileChunkView packet;
      Check(crossdesk::DecodeFileChunk(bytes, length, &packet), "sender emitted invalid packet");
      sent_bytes += packet.payload_size; wire.emplace_back(bytes, bytes + length); return 0;
    }, [&](const auto&, double progress, bool sending, const auto&) {
      if (sending && progress == 1) finished = true;
    }, {false, false, 4}); // Same ownership/publication options as the iOS bridge.
    std::vector<double> progress;
    std::string published;
    Session receiver([&](const char*, const char* bytes, size_t length) { sender.Ack(bytes, length); return 0; },
        [&](const auto&, double value, bool sending, const auto& path) {
          if (!sending) { progress.push_back(value); if (value == 1) published = path; }
        }, {false, false, 4});
    receiver.SetDirectory(root / "Received");
    Check(sender.Start(source, "original.bin"), "start");
    for (int i = 0; i < 200; ++i) {
      const auto previous = sent_bytes; sender.Pump();
      Check(sent_bytes - previous <= crossdesk::kFileChunkSize, "one pump monopolized the queue with multiple chunks");
    }
    Check(sent_bytes == 1024 * 1024 && !finished && sender.Sending(), "ACK backpressure did not bound queued file bytes");
    auto invalid = crossdesk::EncodeFileTransferAck({crossdesk::kFileAckMagic, sender.Snapshot().id, payload.size(), payload.size(), 1});
    sender.Ack(invalid.data(), invalid.size());
    Check(!finished && sender.Snapshot().acknowledged == 0, "unearned completion ACK accepted");
    // Deliver the final packet of the first window before earlier packets.
    auto last = std::move(wire.back()); wire.pop_back(); receiver.Receive(last.data(), last.size());
    Check(!fs::exists(root / "Received/original.bin") && published.empty(), "incomplete bytes visible as completed file");
    while (!finished) {
      while (!wire.empty()) {
        auto packet = std::move(wire.front()); wire.pop_front(); receiver.Receive(packet.data(), packet.size());
      }
      sender.Pump();
    }
    Check(Read(source) == payload, "iOS original picker file was deleted or changed");
    Check(Read(published) == payload && progress.size() > 3, "received content/progress");
    Check(published == (root / "Received/original.bin").string(), "iOS received files changed location");
    // A second download must not overwrite a previously published file.
    std::string name = "original.bin", replacement = "new";
    auto packet = crossdesk::EncodeFileChunk(500, 0, replacement.size(), replacement.data(), replacement.size(), &name, true, true);
    receiver.Receive(packet.data(), packet.size());
    Check(Read(root / "Received/original.bin") == payload && Read(published) == replacement, "received-name conflict overwrote data");
    // Disconnect removes incomplete staging files; it preserves original and completed files.
    name = "unfinished.bin";
    packet = crossdesk::EncodeFileChunk(501, 0, 100, replacement.data(), replacement.size(), &name, true, false);
    receiver.Receive(packet.data(), packet.size()); receiver.Cancel();
    Check(!fs::exists(root / "Received/unfinished.bin"), "disconnect exposed incomplete file");
    for (const auto& file : fs::directory_iterator(root / "Received"))
      Check(file.path().filename().string().rfind(".crossdesk-", 0) != 0, "disconnect left staging files");
    Check(sender.Start(source, "again.bin"), "new transfer"); sender.Pump(); sender.Cancel();
    Check(sender.Snapshot().status == Status::Failed && fs::exists(source), "disconnect removed original or failed to stop transfer");
    fs::remove_all(root);
    std::cout << "PASS: iOS engine options, one-chunk pumps, 1 MiB ACK window, invalid ACK rejection, out-of-order receive, no overwrite and disconnect cleanup\n";
  } catch (const std::exception& error) { fs::remove_all(root); std::cerr << error.what() << '\n'; return 1; }
}
