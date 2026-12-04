#include "mobile_file_browser.h"
#include "mobile_file_transfer_session.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using crossdesk::FileBrowser;
using crossdesk::mobile_controller::MobileFileBrowser;
using crossdesk::mobile_controller::FileTransferSession;
using crossdesk::file_transfer::Session;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
std::string Text(const fs::path& path) { auto value = path.u8string(); return {value.begin(), value.end()}; }
Json Wire(const Json& value) { return Json::parse(value.dump()); }
std::string Read(const fs::path& path) { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }
struct Harness {
  fs::path root;
  std::mutex mutex;
  uint64_t epoch = 7;
  std::atomic<uint64_t> receive_epoch{7};
  std::deque<MobileFileBrowser::Upload> desktop_uploads;
  std::vector<crossdesk::file_transfer::ReceiveState> received;
  std::vector<Json> events;
  std::unique_ptr<FileTransferSession> phone_files;
  std::unique_ptr<Session> desktop_files;
  std::unique_ptr<MobileFileBrowser> phone;
  std::unique_ptr<FileBrowser> desktop;
  explicit Harness(fs::path path) : root(std::move(path)) {
    fs::create_directories(root / "phone"); fs::create_directories(root / "desktop"); fs::create_directories(root / "trash");
    phone_files = std::make_unique<FileTransferSession>([this](const char* stream, const char* data, size_t size) {
      if (std::string(stream) == crossdesk::kFileFeedbackStream) desktop_files->Ack(data, size);
      else desktop_files->Receive(data, size);
      return 0;
    }, [](const auto&, double, bool, const auto&) {}, [this](const auto& state) { std::lock_guard lock(mutex); received.push_back(state); }, true);
    phone_files->SetDirectory(root / "phone");
    desktop_files = std::make_unique<Session>([this](const char* stream, const char* data, size_t size) {
      if (std::string(stream) == crossdesk::kFileFeedbackStream) phone_files->Ack(data, size);
      else phone_files->Receive(data, size);
      return 0;
    }, Session::Progress{}, crossdesk::file_transfer::Options{false, false, 4, true});
    desktop_files->SetDirectory(root / "desktop");
    phone = std::make_unique<MobileFileBrowser>(root / "phone", [this](auto id, const auto& destination) {
      return phone_files->ReserveDirectory(id, destination);
    });
    desktop = std::make_unique<FileBrowser>([this](const auto&, const auto& message) {
      phone->Receive(receive_epoch, Wire(message)); return true;
    }, [this](const auto&, const auto& path, auto id) {
      std::lock_guard lock(mutex); desktop_uploads.push_back({id, path}); return true;
    }, [this](const auto&, auto id, const auto& destination) { return desktop_files->ReserveDirectory(id, destination); },
    [this](const auto&, auto id) { return desktop_files->Snapshot().id == id && desktop_files->CancelSend(); },
    [this](const auto& path) { fs::rename(path, root / "trash" / path.filename()); return true; },
    FileBrowser::Authorize{}, [this](const auto&, auto id, bool paused, uint64_t rate) {
      return desktop_files->Snapshot().id == id && desktop_files->SetFlow(paused, rate);
    });
    phone->Connection(epoch, true);
  }
  ~Harness() { desktop->Stop(); phone->Stop(); }
  void Step() {
    for (const auto& packet : phone->TakePackets(epoch)) desktop->Handle("phone", Wire(packet));
    for (auto& event : phone->TakeEvents(epoch)) events.push_back(std::move(event));
    if (!phone_files->Sending()) if (auto file = phone->TakeUpload(epoch))
      Check(phone_files->Start(file->path, Text(fs::path(file->path).filename()), Session::Clock::now(), file->id), "phone file start");
    if (!desktop_files->Sending()) {
      std::optional<MobileFileBrowser::Upload> file;
      { std::lock_guard lock(mutex); if (!desktop_uploads.empty()) { file = desktop_uploads.front(); desktop_uploads.pop_front(); } }
      if (file) Check(desktop_files->Start(file->path, Text(fs::path(file->path).filename()), Session::Clock::now(), file->id), "desktop file start");
    }
    phone_files->Pump(); desktop_files->Pump();
    std::this_thread::sleep_for(1ms);
  }
  template<class Predicate> void Until(Predicate done) {
    const auto end = Session::Clock::now() + 5s;
    while (!done()) { if (Session::Clock::now() >= end) throw std::runtime_error("timed out"); Step(); }
  }
  Json Result(uint32_t id) {
    Json result;
    Until([&] { for (auto it = events.begin(); it != events.end(); ++it) {
      if (it->at("id") == id && !it->at("result").value("loading", false)) {
        result = it->at("result"); events.erase(it); return true;
      }
    } return false; });
    return result;
  }
};
}
int main() {
  const auto root = fs::temp_directory_path() / ("crossdesk-mobile-files-" + std::to_string(Session::Clock::now().time_since_epoch().count()));
  try {
    {
      Harness h(root);
      fs::create_directories(root / "desktop/many");
      for (int i = 0; i < 1100; ++i) std::ofstream(root / "desktop/many" / std::to_string(i));
      const auto listing = h.Result(h.phone->List(h.epoch, Text(root / "desktop/many")));
      Check(listing.value("ok", false) && listing.at("entries").size() == 1100 && listing.value("trash_supported", false), "pagination/capabilities");
      Check(h.phone->SupportsFlow(), "flow capability negotiation");
      auto mutate = [&](const char* op, const fs::path& path, const std::string& name = "") {
        return h.Result(h.phone->Mutate(h.epoch, op, Text(path), name));
      };
      Check(mutate("mkdir", root / "desktop", "中文目录").value("ok", false), "unicode mkdir");
      const auto chinese = root / "desktop" / fs::path(std::u8string(u8"中文目录"));
      Check(mutate("rename", chinese, "renamed").value("ok", false), "rename");
      std::ofstream(root / "desktop/existing") << "preserve";
      Check(!mutate("rename", root / "desktop/renamed", "existing").value("ok", true) && Read(root / "desktop/existing") == "preserve", "overwrite prevention");
      Check(mutate("trash", root / "desktop/existing").value("ok", false) && Read(root / "trash/existing") == "preserve", "trash");

      const std::string data(3 * 1024 * 1024 + 17, 'x');
      std::ofstream(root / "desktop/download.bin", std::ios::binary).write(data.data(), data.size());
      Check(h.phone->Download(h.epoch, Text(root / "desktop/download.bin")), "download request");
      h.Until([&] { std::lock_guard lock(h.mutex); return !h.received.empty() && h.received.back().status == crossdesk::file_transfer::ReceiveStatus::Completed; });
      {
        std::lock_guard lock(h.mutex);
        Check(h.received.size() > 2 && h.received[1].received > 0 && h.received[1].received < data.size(), "real intermediate receive bytes");
        const auto& result = h.received.back();
        Check(result.received == data.size() && Read(result.path) == data, "download contents/published path");
        Check(fs::path(result.path).lexically_relative(root / "phone").string().find("..") == std::string::npos, "download escaped cache");
      }
      fs::create_directories(root / "staged");
      const auto upload = root / "staged" / fs::path(std::u8string(u8"手机上传.bin"));
      std::ofstream(upload, std::ios::binary).write(data.data(), data.size());
      Check(h.phone->UploadFile(h.epoch, Text(upload), Text(root / "desktop")), "upload request");
      h.Until([&] { return h.phone_files->Snapshot().status == crossdesk::file_transfer::Status::Completed; });
      Check(!fs::exists(upload) && Read(root / "desktop" / upload.filename()) == data, "upload destination/name/source ownership");

      Check(h.phone->Download(h.epoch, Text(root / "desktop/download.bin")), "second download");
      h.Until([&] { return h.desktop_files->Sending(); });
      const auto id = h.desktop_files->Snapshot().id;
      h.phone->ControlDownload(h.epoch, id, true, 1024 * 1024);
      h.Until([&] { std::lock_guard lock(h.mutex); return h.desktop_files->Snapshot().paused && h.received.back().paused; });
      const auto paused_bytes = h.desktop_files->Snapshot().acknowledged;
      for (int i = 0; i < 20; ++i) h.Step();
      Check(h.desktop_files->Snapshot().acknowledged == paused_bytes && h.desktop_files->Snapshot().bytes_per_second == 1024 * 1024, "pause/rate not applied");
      h.phone->ControlDownload(h.epoch, id, false, 0);
      h.Until([&] { return h.desktop_files->Snapshot().acknowledged > paused_bytes; });
      h.phone_files->CancelReceive(id); h.phone->CancelDownload(h.epoch, id);
      h.Until([&] { return !h.desktop_files->Sending(); });
      {
        std::lock_guard lock(h.mutex);
        Check(h.received.back().id == id && h.received.back().status == crossdesk::file_transfer::ReceiveStatus::Cancelled && h.received.back().path.empty(), "cancelled receive exposed incomplete file");
      }
      for (int i = 0; i < 10; ++i) h.Step();
      Check(!h.desktop_files->Sending(), "cancelled transfer restarted");

      // Requests from the desktop cannot expose or mutate the phone filesystem.
      const auto attack = [&](std::string op, Json fields) {
        fields["type"] = "file_browser"; fields["version"] = 1; fields["id"] = 900u; fields["op"] = op;
        h.phone->Receive(h.epoch, Wire(fields));
        auto packets = h.phone->TakePackets(h.epoch);
        Check(!packets.empty() && !packets.back().value("ok", true), "host filesystem request accepted");
      };
      attack("list", {{"path", "/"}});
      attack("mkdir", {{"path", Text(root / "phone")}, {"name", "injected"}});
      attack("prepare", {{"destination", Text(root / "outside")}, {"items", Json::array({{{"file_id", 12u}, {"directory", ""}}})}});
      Check(!fs::exists(root / "phone/injected") && !fs::exists(root / "outside"), "unsolicited file write");
      Check(h.phone->Download(h.epoch, Text(root / "desktop/download.bin")), "prepare token setup");
      std::string token;
      const auto deadline = Session::Clock::now() + 5s;
      while (token.empty() && Session::Clock::now() < deadline) {
        for (const auto& packet : h.phone->TakePackets(h.epoch)) if (packet.value("op", "") == "copy") token = packet.at("destination");
        std::this_thread::sleep_for(1ms);
      }
      Check(!token.empty(), "missing download token");
      attack("prepare", {{"destination", token}, {"items", Json::array({{{"file_id", 13u}, {"directory", "../outside"}}})}});
      attack("prepare", {{"destination", token}, {"items", Json::array({{{"file_id", 13u}, {"directory", "C:\\outside"}}})}});

      // A detached picker/confirmation must not mutate a new connection.
      h.phone->Mutate(h.epoch, "mkdir", Text(root / "desktop"), "stale");
      h.phone->Connection(++h.epoch, true); h.receive_epoch = h.epoch;
      Check(h.phone->List(h.epoch - 1, "/") == 0, "stale epoch accepted");
      for (int i = 0; i < 20; ++i) h.Step();
      Check(!fs::exists(root / "desktop/stale"), "old queued command replayed");
      Check(h.Result(h.phone->List(h.epoch, Text(root / "desktop"))).value("ok", false), "new connection unusable");
    }
    fs::remove_all(root);
    std::cout << "PASS: mobile/desktop pagination, mutations, bidirectional 3 MiB transfer, exact progress, pause/resume/rate/cancel, controller-only storage and connection epochs\n";
  } catch (const std::exception& error) {
    fs::remove_all(root); std::cerr << error.what() << '\n'; return 1;
  }
}
