#include "mobile_file_browser.h"
#include <optional>

namespace crossdesk::mobile_controller {
namespace fs = std::filesystem;
namespace {
bool Text(const std::string& text) { return text.size() <= 4096 && text.find('\0') == std::string::npos; }
bool RelativeDirectory(const std::string& value) {
  if (!Text(value) || value.find_first_of("\\:") != std::string::npos) return false;
  fs::path path(value);
  if (path.is_absolute()) return false;
  for (const auto& part : path) if (part == "." || part == "..") return false;
  return true;
}
std::string Utf8(const fs::path& path) { auto value = path.u8string(); return {value.begin(), value.end()}; }
}
MobileFileBrowser::MobileFileBrowser(fs::path root, Reserve reserve)
    : root_(std::move(root)), browser_(
          [this](const auto& peer, const auto& message) { return Send(peer, message); },
          [this](const auto& peer, const auto& path, auto id) { return Enqueue(peer, path, id); },
          [this, reserve](const auto& peer, auto id, const auto& path) { return Current(peer) && reserve(id, path); },
          {}, {}, [this](const auto& peer) { return Current(peer); }) {}
MobileFileBrowser::~MobileFileBrowser() { Stop(); }
bool MobileFileBrowser::Current(const std::string& peer) {
  std::lock_guard lock(mutex_);
  return ready_ && !stopped_ && peer == std::to_string(epoch_);
}
std::string MobileFileBrowser::Peer(uint64_t epoch) {
  std::lock_guard lock(mutex_);
  return epoch && epoch == epoch_ && ready_ && !stopped_ ? std::to_string(epoch) : "";
}
void MobileFileBrowser::ClearLocked() {
  packets_.clear(); downloads_.clear(); listing_ = 0;
  // Picker copies belong to this session; remove ones not yet handed to the engine.
  for (const auto& file : uploads_) { std::error_code ec; fs::remove(file.path, ec); }
  uploads_.clear();
  if (!preparing_upload_.empty()) { std::error_code ec; fs::remove(preparing_upload_, ec); preparing_upload_.clear(); }
}
void MobileFileBrowser::Connection(uint64_t epoch, bool ready) {
  std::string old;
  {
    std::lock_guard lock(mutex_);
    if (stopped_ || (epoch_ == epoch && ready_ == ready)) return;
    old = std::to_string(epoch_); ClearLocked(); epoch_ = epoch; ready_ = ready; flow_supported_ = false;
  }
  browser_.Disconnect(old);
  if (ready) Send(std::to_string(epoch), {{"type", "file_browser"}, {"version", 1},
      {"id", UINT32_MAX}, {"op", "capabilities"}});
}
void MobileFileBrowser::Stop() {
  { std::lock_guard lock(mutex_); if (stopped_) return; stopped_ = true; ready_ = false; }
  browser_.Stop();
  std::lock_guard lock(mutex_); ClearLocked();
}
bool MobileFileBrowser::Send(const std::string& peer, const Json& message) {
  std::lock_guard lock(mutex_);
  if (!ready_ || stopped_ || peer != std::to_string(epoch_) || packets_.size() >= 512) return false;
  packets_.push_back(message); return true;
}
bool MobileFileBrowser::Enqueue(const std::string& peer, const std::string& path, uint32_t id) {
  std::lock_guard lock(mutex_);
  if (!ready_ || stopped_ || peer != std::to_string(epoch_) || uploads_.size() >= 128) return false;
  if (preparing_upload_ == path) preparing_upload_.clear();
  uploads_.push_back({id, path}); return true;
}
uint32_t MobileFileBrowser::List(uint64_t epoch, const std::string& path) {
  const auto peer = Peer(epoch); if (peer.empty() || !Text(path)) return 0;
  if (listing_) browser_.CancelList(peer, listing_);
  return listing_ = browser_.List(peer, path, false);
}
uint32_t MobileFileBrowser::Mutate(uint64_t epoch, const std::string& op,
                                  const std::string& path, const std::string& name) {
  const auto peer = Peer(epoch);
  if (peer.empty() || !Text(path) || !Text(name) || (op != "mkdir" && op != "rename" && op != "trash")) return 0;
  return browser_.Mutate(peer, op, path, name, false);
}
bool MobileFileBrowser::Download(uint64_t epoch, const std::string& path) {
  const auto peer = Peer(epoch); if (peer.empty() || path.empty() || !Text(path)) return false;
  std::string token;
  {
    std::lock_guard lock(mutex_);
    if (downloads_.size() >= 32) return false;
    token = "mobile-" + std::to_string(epoch) + "-" + std::to_string(++next_download_);
    std::error_code ec;
    const auto target = root_ / token;
    if (!fs::create_directories(target, ec) || ec) return false;
    downloads_.emplace(token, DownloadTarget{target});
  }
  browser_.Copy(peer, {path}, token, true, token); return true;
}
bool MobileFileBrowser::UploadFile(uint64_t epoch, const std::string& path, const std::string& destination) {
  const auto peer = Peer(epoch);
  if (peer.empty() || !Text(path) || !Text(destination) || destination.empty() || destination == "@roots") return false;
  std::string token;
  {
    std::lock_guard lock(mutex_);
    if (!preparing_upload_.empty() || !uploads_.empty()) return false;
    preparing_upload_ = path;
    token = preparing_upload_token_ = "upload-" + std::to_string(epoch) + "-" + std::to_string(++next_download_);
  }
  browser_.Copy(peer, {path}, destination, false, token); return true;
}
void MobileFileBrowser::CancelDownload(uint64_t epoch, uint32_t id) {
  const auto peer = Peer(epoch); if (!peer.empty() && id) browser_.CancelTransfer(peer, id);
}
void MobileFileBrowser::ControlDownload(uint64_t epoch, uint32_t id, bool paused, uint64_t rate) {
  const auto peer = Peer(epoch); if (!peer.empty() && id) browser_.ControlTransfer(peer, id, paused, rate);
}
void MobileFileBrowser::Receive(uint64_t epoch, Json message) {
  const auto peer = Peer(epoch); if (peer.empty()) return;
  try {
    if (message.at("type") != "file_browser" || message.at("version") != 1 ||
        !message.at("id").is_number_unsigned() || message.at("id").get<uint64_t>() > UINT32_MAX ||
        !message.at("id").get<uint32_t>()) return;
    const auto op = message.at("op").get<std::string>();
    if (message.value("transfer_control_version", Json{}) == 1) flow_supported_ = true;
    if (op == "reply") {
      // Bound the aggregate directory held by the mobile UI.
      if (message.contains("total") && (!message["total"].is_number_unsigned() || message["total"].get<uint64_t>() > 20000))
        message = {{"type", "file_browser"}, {"version", 1}, {"id", message.at("id")},
                   {"op", "reply"}, {"ok", false}, {"error", "too_many_entries"}};
    } else if (op == "notice") {
      std::lock_guard lock(mutex_);
      downloads_.erase(message.value("transfer_id", std::string{}));
    } else if (op == "prepare") {
      bool allowed = false;
      {
        std::lock_guard lock(mutex_);
        const auto found = downloads_.find(message.at("destination").get<std::string>());
        const auto& items = message.at("items");
        allowed = found != downloads_.end() && items.is_array() && !items.empty() && items.size() <= 64 &&
                  found->second.entries + items.size() <= 4096;
        if (allowed) for (const auto& item : items) {
          if (!item.at("file_id").is_number_unsigned() || item.at("file_id").get<uint64_t>() > UINT32_MAX ||
              !RelativeDirectory(item.at("directory").get<std::string>())) { allowed = false; break; }
        }
        if (allowed) {
          found->second.entries += items.size();
          found->second.expires = std::chrono::steady_clock::now() + std::chrono::seconds(60);
          message["destination"] = Utf8(found->second.path);
        }
      }
      if (!allowed) {
        Send(peer, {{"type", "file_browser"}, {"version", 1}, {"id", message.at("id")},
                    {"op", "reply"}, {"ok", false}, {"error", "invalid_destination"}});
        return;
      }
    } else {
      Send(peer, {{"type", "file_browser"}, {"version", 1}, {"id", message.at("id")},
                  {"op", "reply"}, {"ok", false}, {"error", "unsupported"}});
      return;
    }
    browser_.Handle(peer, std::move(message));
  } catch (...) { /* Invalid peer data never becomes a local filesystem request. */ }
}
std::vector<MobileFileBrowser::Json> MobileFileBrowser::TakePackets(uint64_t epoch) {
  std::lock_guard lock(mutex_);
  if (!ready_ || stopped_ || epoch != epoch_) return {};
  const auto now = std::chrono::steady_clock::now();
  for (auto it = downloads_.begin(); it != downloads_.end();) {
    if (now >= it->second.expires) it = downloads_.erase(it);
    else ++it;
  }
  std::vector<Json> result;
  while (!packets_.empty()) { result.push_back(std::move(packets_.front())); packets_.pop_front(); }
  return result;
}
std::optional<MobileFileBrowser::Upload> MobileFileBrowser::TakeUpload(uint64_t epoch) {
  std::lock_guard lock(mutex_);
  if (!ready_ || stopped_ || epoch != epoch_ || uploads_.empty()) return {};
  auto result = std::move(uploads_.front()); uploads_.pop_front(); return result;
}
MobileFileBrowser::Json MobileFileBrowser::TakeEvents(uint64_t epoch) {
  Json result = Json::array();
  const auto peer = Peer(epoch); if (peer.empty()) return result;
  for (auto& event : browser_.TakeEvents(peer)) {
    if (!event.id && !event.result.value("ok", false)) {
      std::lock_guard lock(mutex_);
      downloads_.erase(event.result.value("transfer_id", std::string{}));
      if (!preparing_upload_.empty() && event.result.value("transfer_id", "") == preparing_upload_token_) {
        std::error_code ec; fs::remove(preparing_upload_, ec); preparing_upload_.clear();
        event.result["upload_failed"] = true;
      }
    }
    result.push_back({{"id", event.id}, {"result", std::move(event.result)}});
  }
  return result;
}
}  // namespace crossdesk::mobile_controller
