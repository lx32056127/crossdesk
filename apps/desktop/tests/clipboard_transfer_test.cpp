#include "features/clipboard/clipboard_file_transfer.h"
#include "features/file_transfer/transfer_notification_state.h"
#include <clipboard_policy.h>
#include "clipboard_file_manifest.h"
#include "filesystem_utf8.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

using namespace std::chrono_literals;
using namespace crossdesk;

namespace {
void Check(bool passed, const char* message) {
  if (!passed) throw std::runtime_error(message);
}

struct Link {
  std::mutex mutex;
  std::condition_variable changed;
  std::shared_ptr<ClipboardFilePromise> offer;
  std::atomic<unsigned> chunks{0}, partial_updates{0}, completed{0};
  std::atomic<unsigned> rejected{0};
  std::atomic<uint32_t> sending_id{0};
  std::atomic<bool> cancelled{false};
  std::atomic<bool> hold_manifest_acks{false};
  std::atomic<size_t> manifest_bytes{0}, manifest_pages{0};
  std::string held_manifest_ack;
  std::unique_ptr<ClipboardFileTransfer> sender, receiver;

  Link() {
    sender = std::make_unique<ClipboardFileTransfer>(
        [this](const std::string& packet) {
          if (static_cast<uint8_t>(packet[0]) == 3) ++chunks;
          if (static_cast<uint8_t>(packet[0]) == 12) {
            manifest_bytes += packet.size() - 9; ++manifest_pages;
          }
          receiver->Receive(packet.data(), packet.size());
          return true;
        }, [] { return std::optional<uint64_t>{1}; }, ClipboardFileTransfer::Offer{},
        [this](uint32_t id, const std::string&, uint64_t total, uint64_t bytes, file_transfer::Status status) {
          sending_id = id;
          if (bytes > 0 && bytes < total) ++partial_updates;
          if (status == file_transfer::Status::Completed) ++completed;
          if (status == file_transfer::Status::Cancelled) cancelled = true;
          changed.notify_all();
        });
    receiver = std::make_unique<ClipboardFileTransfer>(
        [this](const std::string& packet) {
          if (static_cast<uint8_t>(packet[0]) == 6) { ++rejected; changed.notify_all(); }
          if (static_cast<uint8_t>(packet[0]) == 13 && hold_manifest_acks && packet.substr(5) != std::string(4, '\0')) {
            { std::lock_guard lock(mutex); held_manifest_ack = packet; }
            changed.notify_all(); return true;
          }
          sender->Receive(packet.data(), packet.size()); return true;
        },
        [] { return std::optional<uint64_t>{1}; },
        [this](std::shared_ptr<ClipboardFilePromise> value, uint64_t, uint32_t token) {
          value->SetRequest([this, token] { receiver->Paste(token); });
          { std::lock_guard lock(mutex); offer = std::move(value); }
          changed.notify_all();
        });
  }
  ~Link() { sender->Stop(); receiver->Stop(); }
  std::shared_ptr<ClipboardFilePromise> Copy(const std::filesystem::path& source, bool tree = false, bool paged = false) {
    { std::lock_guard lock(mutex); offer.reset(); }
    const auto utf8 = source.u8string();
    sender->Copy({std::string(utf8.begin(), utf8.end())}, tree, paged);
    std::unique_lock lock(mutex);
    Check(changed.wait_for(lock, 5s, [this] { return bool(offer); }), "no clipboard offer");
    return offer;
  }
};

void TestPagedFolders(const std::filesystem::path& directory) {
  const auto root = directory / "large-tree";
  std::filesystem::create_directory(root);
  for (unsigned i = 0; i < 900; ++i)
    std::filesystem::create_directory(root / (std::to_string(i) + std::string(80, 'x')));
  { std::ofstream file(root / "payload.txt"); file << "only transferred on paste"; }
  Link target, untouched;
  target.hold_manifest_acks = true;
  const auto utf8 = root.generic_u8string();
  target.sender->Copy({std::string(utf8.begin(), utf8.end())}, true, true);
  {
    std::unique_lock lock(target.mutex);
    Check(target.changed.wait_for(lock, 5s, [&] {
      return target.manifest_bytes >= clipboard_manifest::kPageWindow && !target.held_manifest_ack.empty();
    }), "paged manifest did not fill its ACK window");
  }
  std::this_thread::sleep_for(100ms);
  {
    std::lock_guard lock(target.mutex);
    Check(target.manifest_bytes == clipboard_manifest::kPageWindow && target.manifest_pages == 4,
          "metadata exceeded its bounded unacknowledged window");
    Check(!target.offer && target.chunks == 0, "partial manifest was published or fetched contents");
    target.hold_manifest_acks = false;
    target.sender->Receive(target.held_manifest_ack.data(), target.held_manifest_ack.size());
  }
  std::shared_ptr<ClipboardFilePromise> offer;
  {
    std::unique_lock lock(target.mutex);
    Check(target.changed.wait_for(lock, 5s, [&] { return bool(target.offer); }), "paged manifest did not finish");
    offer = target.offer;
  }
  const auto other = untouched.Copy(root, true, true);
  Check(offer->entries().size() == 902 && other->entries().size() == 902 && target.chunks == 0 && untouched.chunks == 0,
        "large tree was truncated or copied eagerly");
  auto paste = std::async(std::launch::async, [offer] { return offer->Wait(); });
  if (paste.wait_for(15s) != std::future_status::ready) { offer->Cancel(); throw std::runtime_error("large tree paste timed out"); }
  const auto files = paste.get();
  Check(files && files->paths.size() == 902 && untouched.chunks == 0, "large tree paste failed or reached the wrong target");
  const auto pasted = PathFromUtf8(files->paths[0]);
  Check(std::filesystem::is_empty(pasted / (std::string("899") + std::string(80, 'x'))), "last empty directory was lost");
  std::ifstream input(pasted / "payload.txt");
  Check(std::string(std::istreambuf_iterator<char>(input), {}) == "only transferred on paste", "paged tree contents differ");
}

std::string ManifestPacket(uint8_t type, uint32_t token, uint32_t value, std::string_view bytes = {}) {
  std::string packet(9, '\0'); packet[0] = static_cast<char>(type);
  for (int i = 0; i < 4; ++i) {
    packet[1 + i] = static_cast<char>(token >> (8 * i));
    packet[5 + i] = static_cast<char>(value >> (8 * i));
  }
  packet += bytes; return packet;
}

void TestPagedValidation() {
  Link hostile;
  const auto send = [&](const std::string& packet) { hostile.receiver->Receive(packet.data(), packet.size()); };
  const auto wait_reject = [&](unsigned count) {
    std::unique_lock lock(hostile.mutex);
    Check(hostile.changed.wait_for(lock, 5s, [&] { return hostile.rejected >= count; }) && !hostile.offer,
          "invalid paged metadata was not rejected before publication");
  };
  send(ManifestPacket(11, 1, clipboard_manifest::kMaxPagedBytes + 1)); wait_reject(1);
  send(ManifestPacket(11, 2, 100)); send(ManifestPacket(12, 2, 1, std::string(100, ' '))); wait_reject(2);
  send(ManifestPacket(11, 3, 100)); send(ManifestPacket(12, 3, 0, std::string(101, ' '))); wait_reject(3);
  send(ManifestPacket(11, 4, 100)); send(ManifestPacket(12, 4, 0, std::string(100, ' '))); wait_reject(4);
  send(ManifestPacket(11, 5, 100));
  auto cancel = ManifestPacket(5, 5, 0); cancel.resize(5); send(cancel);
  send(ManifestPacket(12, 5, 0, std::string(100, ' ')));
  send(ManifestPacket(11, 6, 1)); wait_reject(5);
  std::lock_guard lock(hostile.mutex);
  Check(!hostile.offer && !hostile.receiver->Current(5), "cancelled manifest was revived by late pages");
}

void TestFolders(const std::filesystem::path& directory) {
  const auto root = directory / PathFromUtf8("资料");
  std::filesystem::create_directories(root / "empty");
  std::filesystem::create_directories(root / "nested");
  { std::ofstream file(root / "nested" / "same.txt"); file << "nested bytes"; }
  { std::ofstream file(root / "same.txt"); file << "root bytes"; }
  { std::ofstream file(root / "zero.bin"); }
  Link target, untouched;
  const auto offer = target.Copy(root, true);
  const auto other = untouched.Copy(root, true);
  Check(offer->entries().size() == 6 && offer->entries()[0].directory, "folder metadata missing");
  Check(target.chunks == 0 && untouched.chunks == 0, "folder listing fetched contents");
  auto paste = std::async(std::launch::async, [offer] { return offer->Wait(); });
  if (paste.wait_for(10s) != std::future_status::ready) {
    offer->Cancel(); throw std::runtime_error("folder paste timed out");
  }
  const auto files = paste.get();
  Check(files && files->paths.size() == offer->entries().size(), "folder paste missing entries");
  const auto pasted = PathFromUtf8(files->paths[0]);
  Check(std::filesystem::is_directory(pasted / "empty") && std::filesystem::is_empty(pasted / "empty"), "empty directory lost");
  for (const auto& [name, expected] : std::vector<std::pair<std::string, std::string>>{
      {"nested/same.txt", "nested bytes"}, {"same.txt", "root bytes"}, {"zero.bin", ""}}) {
    std::ifstream input(pasted / PathFromUtf8(name), std::ios::binary);
    Check(input.is_open() && std::string(std::istreambuf_iterator<char>(input), {}) == expected, "tree contents or nesting differ");
  }
  Check(untouched.chunks == 0 && offer->Wait() == files, "folder paste fetched another target or repeated download");
  Link empty;
  const auto empty_offer = empty.Copy(root / "empty", true);
  auto empty_paste = std::async(std::launch::async, [empty_offer] { return empty_offer->Wait(); });
  if (empty_paste.wait_for(5s) != std::future_status::ready) { empty_offer->Cancel(); throw std::runtime_error("empty folder timed out"); }
  const auto empty_files = empty_paste.get();
  Check(empty_files && std::filesystem::is_directory(PathFromUtf8(empty_files->paths[0])) && empty.chunks == 0,
        "empty directory required nonexistent file contents");
}

void TestTreeValidation() {
  using Entry = ClipboardFilePromise::Entry;
  using clipboard_manifest::Validate;
  for (const auto* name : {"../outside", "/absolute", "a/../b", "a\\b", "a//b", "a/", "C:stream", "file:stream", "CON", "com1.txt", "file.", "file "})
    Check(!clipboard_manifest::ValidName(name, true), "unsafe tree path accepted");
  Check(!Validate({{1, "root", 0, true}, {2, "root/file", 1}, {3, "root/File", 1}}, true), "case alias accepted");
  Check(!Validate({{1, "root", 0}, {2, "root/file", 1}}, true), "file accepted as directory parent");
  Check(!Validate({{1, "root/file", 1}}, true), "implicit parent accepted");
  Check(!Validate({{1, "root", 0, true}, {1, "root/file", 1}}, true), "duplicate file ID accepted");
  Check(!Validate({{1, "root", 1, true}}, true), "directory with bytes accepted");
  Check(!Validate({{1, "root", 0, true}}, false), "tree sent to old receiver");
  std::vector<Entry> large;
  for (size_t i = 0; i <= clipboard_manifest::kMaxEntries; ++i) large.push_back({uint32_t(i + 1), std::to_string(i), 0});
  Check(!Validate(large, true), "unbounded manifest accepted");
  Link hostile;
  const auto payload = nlohmann::json::array({{{"id", 1}, {"name", "../escape"}, {"size", 0}, {"directory", true}}}).dump();
  std::string packet(5, '\0'); packet[0] = 10; packet[1] = 1; packet += payload;
  hostile.receiver->Receive(packet.data(), packet.size());
  std::unique_lock lock(hostile.mutex);
  Check(hostile.changed.wait_for(lock, 5s, [&] { return hostile.rejected.load() != 0; }) && !hostile.offer,
        "hostile metadata reached the native clipboard");
}

void TestLazyTransfer(const std::filesystem::path& source, const std::string& contents) {
  Link target, untouched;
  const auto selected = target.Copy(source);
  const auto other = untouched.Copy(source);
  Check(selected->entries()[0].size == contents.size(), "offer size");
  Check(other->entries()[0].name == source.filename().string(), "offer name");
  Check(target.chunks == 0 && untouched.chunks == 0, "copy or metadata query fetched file bytes");
  auto paste = std::async(std::launch::async, [selected] { return selected->Wait(); });
  if (paste.wait_for(10s) != std::future_status::ready) {
    selected->Cancel();
    throw std::runtime_error("paste did not complete");
  }
  const auto files = paste.get();
  Check(files && files->paths.size() == 1, "missing pasted file");
  std::ifstream input(files->paths[0], std::ios::binary);
  const std::string actual{std::istreambuf_iterator<char>(input), {}};
  Check(actual == contents, "pasted contents differ");
  Check(untouched.chunks == 0, "unselected device downloaded the file");
  const auto before = target.chunks.load();
  Check(selected->Wait() == files && target.chunks == before, "repeat paste downloaded again");
  {
    std::unique_lock lock(target.mutex);
    Check(target.changed.wait_for(lock, 5s, [&] { return target.completed.load() != 0; }),
          "sender never received completion");
  }
  if (contents.size() > 1024 * 1024) Check(target.partial_updates != 0, "no intermediate sender progress");
  auto waiting = std::make_shared<ClipboardFilePromise>(other->entries());
  std::promise<void> requested;
  waiting->SetRequest([&requested] { requested.set_value(); });
  auto cancelled = std::async(std::launch::async, [waiting] { return waiting->Wait(); });
  const auto request_status = requested.get_future().wait_for(5s);
  waiting->Cancel();
  Check(request_status == std::future_status::ready, "paste never requested");
  Check(cancelled.wait_for(5s) == std::future_status::ready && !cancelled.get(), "cancel did not wake native paste");
}

void TestPolicyAndNotification() {
  for (unsigned local = 0; local < 4; ++local) for (unsigned remote = 0; remote < 4; ++remote) {
    const ClipboardPolicy a{bool(local & 1), bool(local & 2)}, b{bool(remote & 1), bool(remote & 2)};
    const auto effective = EffectiveClipboardPolicy(a, b);
    Check(effective.send == (a.send && b.receive) && effective.receive == (a.receive && b.send),
          "direction policy failed");
    const auto decoded = ReadClipboardPolicy(ClipboardPolicyJson(a));
    Check(decoded && decoded->send == a.send && decoded->receive == a.receive, "policy round trip");
    ClipboardPolicyState sender, receiver;
    sender.SetLocal(a); receiver.SetLocal(b);
    receiver.SetSupported(true);
    const auto message = sender.Message();
    Check(receiver.Receive(message.data(), message.size()), "policy packet rejected");
    Check(receiver.Effective().send == (b.send && a.receive) &&
          receiver.Effective().receive == (b.receive && a.send), "packet directions reversed");
    for (const auto& invalid : {"{", "{}", "[]", "{\"version\":2,\"send\":true,\"receive\":true}",
                               "{\"version\":1,\"send\":0,\"receive\":true}"})
      Check(!receiver.Receive(invalid, std::char_traits<char>::length(invalid)), "malformed policy accepted");
    Check(receiver.Effective().send == (b.send && a.receive), "invalid packet changed policy");
    const std::string oversized(257, ' ');
    Check(!receiver.Receive(oversized.data(), oversized.size()), "oversized policy accepted");
    receiver.ResetRemote();
    Check(!receiver.supported() && receiver.Effective().send == b.send &&
          receiver.Effective().receive == b.receive, "reconnect did not reset remote policy");
  }
  Check(!ReadClipboardPolicy({{"send", "true"}, {"receive", true}}), "invalid policy accepted");
  using Clock = std::chrono::steady_clock;
  auto now = Clock::time_point{};
  transfer_notification::Presentation popup;
  Check(popup.ShowNotification(false, false, false, now), "active notification hidden");
  now += 1h;
  Check(popup.ShowNotification(false, false, false, now), "long transfer auto-dismissed");
  Check(popup.ShowNotification(false, false, true, now), "result immediately hidden");
  Check(popup.ShowNotification(false, false, true, now + 4999ms), "result hidden too early");
  Check(!popup.ShowNotification(false, false, true, now + 5s), "result not closed after five seconds");
  Check(!popup.ShowNotification(false, false, true, now + 6s), "result reopened");
  transfer_notification::Presentation seen;
  Check(!seen.ShowNotification(true, true, true, now), "duplicate browser notification");
  Check(!seen.ShowNotification(false, false, true, now + 1s), "seen browser result reopened");
}
}  // namespace

int main() {
  const auto directory = std::filesystem::temp_directory_path() /
      ("crossdesk-clipboard-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    std::filesystem::create_directories(directory);
    std::string contents(3 * 1024 * 1024 + 17, '\0');
    for (size_t i = 0; i < contents.size(); ++i) contents[i] = static_cast<char>(i * 31);
    const auto source = directory / "payload.bin";
    { std::ofstream output(source, std::ios::binary); output.write(contents.data(), contents.size()); }
    TestPolicyAndNotification();
    TestTreeValidation();
    TestPagedValidation();
    TestFolders(directory);
    TestPagedFolders(directory);
    TestLazyTransfer(source, contents);
    { std::ofstream output(source, std::ios::binary | std::ios::trunc); }
    TestLazyTransfer(source, "");
    std::filesystem::remove_all(directory);
    std::cout << "clipboard transfer, direction policy and notification timing passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::filesystem::remove_all(directory);
    std::cerr << error.what() << '\n';
    return 1;
  }
}
