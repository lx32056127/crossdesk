#include "clipboard.h"
#include "platform/linux/clipboard_fuse_mount.h"
#include <SDL3/SDL_clipboard.h>
#include <spdlog/spdlog.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

// Replace the mount and OS clipboard boundaries. Exercise the real filesystem
// adapter without mounting FUSE or changing the desktop's current clipboard.
namespace crossdesk {
namespace {
clipboard_detail::FileSystem* mounted = nullptr;
std::vector<std::string> published;
}
std::shared_ptr<spdlog::logger> get_logger() { return spdlog::default_logger(); }
bool Clipboard::SetFiles(const std::vector<std::string>& paths) { published = paths; return true; }
std::optional<std::vector<std::string>> Clipboard::GetFiles() { return published; }
namespace clipboard_detail {
struct TestMount : FuseMount { ~TestMount() { mounted = nullptr; } };
std::unique_ptr<FuseMount> MountFuse3(FileSystem& files, const std::string&, bool& available) {
  available = true; mounted = &files; return std::make_unique<TestMount>();
}
std::unique_ptr<FuseMount> MountFuse2(FileSystem&, const std::string&, bool&) { return {}; }
}
}
extern "C" bool SDL_ClearClipboardData() { crossdesk::published.clear(); return true; }

using namespace crossdesk;
void Check(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
int main() {
  auto cache = std::make_shared<ClipboardFilePromise::Files>();
  try {
    std::string pattern = (std::filesystem::temp_directory_path() / "crossdesk-tree-test-XXXXXX").string();
    Check(mkdtemp(pattern.data()) != nullptr, "cache creation failed");
    cache->directory = pattern;
    const auto source = cache->directory / "payload";
    { std::ofstream output(source); output << "payload"; }
    cache->paths = {"", "", source.string(), source.string()};
    auto offer = std::make_shared<ClipboardFilePromise>(std::vector<ClipboardFilePromise::Entry>{
        {1, "folder", 0, true}, {2, "folder/empty", 0, true},
        {3, "folder/data.bin", 7}, {4, "other.bin", 7}});
    int requests = 0;
    offer->SetRequest([&] { ++requests; offer->Resolve(cache); });
    Check(Clipboard::SetFileOffer(offer) && mounted, "mock mount failed");
    Check(published.size() == 2 && published[0].ends_with("/folder") && published[1].ends_with("/other.bin"),
          "nested entries were published as independent copies");
    struct stat info{};
    Check(mounted->Stat("/folder/empty", &info) == 0 && S_ISDIR(info.st_mode), "empty directory stat failed");
    Check(mounted->Stat("/folder/data.bin", &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 7, "file metadata differs");
    std::vector<std::string> children;
    Check(mounted->ReadDirectory("/folder", [&](const char* name) { children.emplace_back(name); return 0; }) == 0 &&
          children == std::vector<std::string>{".", "..", "empty", "data.bin"}, "directory listing differs");
    Check(requests == 0 && mounted->Stat("/folder/../other.bin", &info) != 0, "metadata read downloaded or escaped paths");
    uint64_t handle = 0;
    Check(mounted->Open("/folder/data.bin", O_WRONLY, handle) != 0 && requests == 0, "write access requested contents");
    Check(mounted->Open("/folder/data.bin", O_RDONLY, handle) == 0 && requests == 1, "open did not request paste");
    char bytes[8]{};
    Check(mounted->Read(bytes, 7, 0, handle) == 7 && std::string(bytes, 7) == "payload", "nested read used wrong entry");
    mounted->Release(handle);
    Check(Clipboard::OwnsFileOffer(offer), "clipboard ownership lost");
    offer->Cancel();
    Check(mounted->Open("/other.bin", O_RDONLY, handle) != 0, "cancelled offer remained readable");
    Clipboard::ClearFileOffer();
    std::cout << "Linux clipboard tree listing, lazy read, cancellation and root selection passed (mock mount)\n";
  } catch (const std::exception& error) {
    Clipboard::ClearFileOffer(); std::cerr << error.what() << '\n'; return 1;
  }
}
