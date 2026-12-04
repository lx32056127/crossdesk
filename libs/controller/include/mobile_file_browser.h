#ifndef CROSSDESK_MOBILE_FILE_BROWSER_H
#define CROSSDESK_MOBILE_FILE_BROWSER_H

#include "file_browser.h"
#include <deque>
#include <optional>
#include <set>

namespace crossdesk::mobile_controller {

// Controller-only adapter. Its worker never holds a platform peer or calls RTC.
// The peer may prepare only explicitly requested downloads in private storage;
// it cannot browse, upload, rename or remove files on the phone.
class MobileFileBrowser {
 public:
  using Json = FileBrowser::Json;
  struct Upload { uint32_t id; std::string path; };
  using Reserve = std::function<bool(uint32_t, const std::filesystem::path&)>;
  MobileFileBrowser(std::filesystem::path root, Reserve reserve);
  ~MobileFileBrowser();
  void Connection(uint64_t epoch, bool ready);
  uint32_t List(uint64_t epoch, const std::string& path);
  uint32_t Mutate(uint64_t epoch, const std::string& op,
                  const std::string& path, const std::string& name);
  bool Download(uint64_t epoch, const std::string& path);
  bool UploadFile(uint64_t epoch, const std::string& path, const std::string& destination);
  void CancelDownload(uint64_t epoch, uint32_t id);
  void ControlDownload(uint64_t epoch, uint32_t id, bool paused, uint64_t rate);
  void Receive(uint64_t epoch, Json message);
  std::vector<Json> TakePackets(uint64_t epoch);
  std::optional<Upload> TakeUpload(uint64_t epoch);
  Json TakeEvents(uint64_t epoch);
  bool SupportsFlow() const { return flow_supported_.load(); }
  void Stop();

 private:
  bool Current(const std::string& peer);
  std::string Peer(uint64_t epoch);
  bool Send(const std::string& peer, const Json& message);
  bool Enqueue(const std::string& peer, const std::string& path, uint32_t id);
  void ClearLocked();
  std::mutex mutex_;
  std::filesystem::path root_;
  uint64_t epoch_ = 0, next_download_ = 0;
  bool ready_ = false, stopped_ = false;
  std::atomic<bool> flow_supported_{false};
  uint32_t listing_ = 0;
  std::deque<Json> packets_;
  std::deque<Upload> uploads_;
  struct DownloadTarget {
    std::filesystem::path path;
    size_t entries = 0;
    std::chrono::steady_clock::time_point expires = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  };
  std::map<std::string, DownloadTarget> downloads_;
  std::string preparing_upload_, preparing_upload_token_;
  FileBrowser browser_;
};
}  // namespace crossdesk::mobile_controller
#endif
