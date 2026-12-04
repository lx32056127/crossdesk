#include "file_browser.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
using crossdesk::FileBrowser;
namespace fs = std::filesystem;
namespace {
void Check(bool passed, const char* reason) { if (!passed) throw std::runtime_error(reason); }
std::string Utf8(const fs::path& path) { const auto s = path.u8string(); return {s.begin(), s.end()}; }
FileBrowser::Json Wait(FileBrowser& browser, uint32_t id) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < deadline) {
    for (auto& event : browser.TakeEvents("peer"))
      if (event.id == id && !event.result.value("loading", false)) return event.result;
    std::this_thread::sleep_for(2ms);
  }
  throw std::runtime_error("operation timed out");
}
}
int main() {
  const auto root = fs::temp_directory_path() /
      ("crossdesk-fileops-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root / "trash");
    std::unique_ptr<FileBrowser> client, host;
    std::atomic<bool> allowed{true}, trash_available{true};
    std::atomic<int> transfer_controls{0};
    std::atomic<bool> flow_advertised{false};
    auto enqueue = [](const auto&, const auto&, uint32_t) { return false; };
    auto reserve = [](const auto&, uint32_t, const auto&) { return false; };
    host = std::make_unique<FileBrowser>([&](const auto&, const auto& value) {
      flow_advertised = value.value("transfer_control_version", 0) == 1;
      client->Handle("peer", value); return true;
    }, enqueue, reserve, FileBrowser::Cancel{}, [&](const fs::path& path) {
      if (!trash_available.load()) return false;
      fs::rename(path, root / "trash" / path.filename()); return true;
    }, [&](const auto&) { return allowed.load(); },
    [&](const std::string& peer, uint32_t id, bool paused, uint64_t rate) {
      if (peer != "peer" || id != 123 || !paused || rate != 1048576) return false;
      ++transfer_controls; return true;
    });
    client = std::make_unique<FileBrowser>([&](const auto&, const auto& value) {
      host->Handle("peer", value); return true;
    }, enqueue, reserve);
    const auto run = [&](const char* op, const fs::path& path, const char* name = "", bool local = false) {
      return Wait(*client, client->Mutate("peer", op, Utf8(path), name, local));
    };
    auto listing = Wait(*client, client->List("peer", Utf8(root), false));
    Check(listing.value("mutation_version", 0) == 1 && listing.value("trash_supported", false), "capabilities lost");
    Check(flow_advertised, "file flow capability was not advertised");
    client->ControlTransfer("peer", 123, true, 1048576);
    const auto controlled = Wait(*client, 0);
    Check(controlled.value("ok", false) && transfer_controls == 1, "remote pause/rate control failed");
    Check(controlled.value("message", "") == "transfer_controlled", "remote flow reply misidentified as new transfer");
    client->ControlTransfer("peer", 124, true, 1048576);
    Check(!Wait(*client, 0).value("ok", true) && transfer_controls == 1, "wrong transfer was controlled");
    allowed = false;
    client->ControlTransfer("peer", 123, true, 1048576);
    Check(!Wait(*client, 0).value("ok", true) && transfer_controls == 1, "revoked file control executed");
    allowed = true;
    Check(run("mkdir", root, "中文目录").value("ok", false), "remote mkdir");
    const auto folder = root / fs::path(std::u8string(u8"中文目录"));
    Check(fs::is_directory(folder), "unicode directory missing");
    Check(run("rename", folder, "renamed").value("ok", false), "remote rename");
    Check(fs::is_directory(root / "renamed") && !fs::exists(folder), "rename did not apply");
    { std::ofstream(root / "existing") << "keep"; }
    Check(run("rename", root / "renamed", "existing").value("error", "") == "already_exists", "rename overwrote destination");
    for (const char* invalid : {"", "../escape", "a/b", "a\\b", "CON", "NUL.txt", "..", "trailing."})
      Check(!run("mkdir", root, invalid).value("ok", true), "invalid child accepted");
    Check(!fs::exists(root.parent_path() / "escape"), "path traversal");
    Check(run("trash", root / "existing").value("ok", false), "remote trash");
    Check(fs::exists(root / "trash/existing") && !fs::exists(root / "existing"), "trash did not preserve file");
    trash_available = false;
    Check(run("trash", root / "renamed").value("error", "") == "trash_unavailable", "trash failure not returned");
    Check(fs::is_directory(root / "renamed"), "trash failure permanently deleted source");
    allowed = false;
    Check(!run("mkdir", root, "forbidden").value("ok", true) && !fs::exists(root / "forbidden"), "authorization not checked at execution");
    allowed = true;
    Check(run("mkdir", root, "local", true).value("ok", false), "local mkdir");
    Check(run("trash", root / "local", "", true).value("error", "") == "trash_unavailable", "missing provider not rejected");
    // Capability metadata must survive a multi-page remote listing too.
    for (int i = 0; i < 520; ++i) std::ofstream(root / "local" / std::to_string(i));
    listing = Wait(*client, client->List("peer", Utf8(root / "local"), false));
    Check(listing.value("ok", false) && listing["entries"].size() == 520 &&
          listing.value("mutation_version", 0) == 1, "pagination lost capabilities or entries");
    host->Stop(); client->Stop();
    fs::remove_all(root);
    std::cout << "file mutations, no-overwrite, trash failure, authorization and pagination passed\n";
  } catch (const std::exception& error) {
    fs::remove_all(root);
    std::cerr << error.what() << '\n';
    return 1;
  }
}
