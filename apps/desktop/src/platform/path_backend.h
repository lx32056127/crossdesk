#ifndef CROSSDESK_PLATFORM_PATH_BACKEND_H_
#define CROSSDESK_PLATFORM_PATH_BACKEND_H_

#include <filesystem>
#include <string>

namespace crossdesk::platform {

std::filesystem::path GetExecutableDirectory();
// Unpacked desktop tools live beside the CLI. A macOS app keeps their data
// in Contents/Resources so codesign can distinguish it from nested code.
inline std::filesystem::path GetBundledToolsDirectory() {
  const auto directory = GetExecutableDirectory();
#ifdef __APPLE__
  if (directory.filename() == "MacOS" && directory.parent_path().filename() == "Contents")
    return directory.parent_path() / "Resources";
#endif
  return directory;
}

std::filesystem::path GetConfigPath(const std::string& app_name);
std::filesystem::path GetCachePath(const std::string& app_name);
std::filesystem::path GetLogPath(const std::string& app_name);

}  // namespace crossdesk::platform

#endif  // CROSSDESK_PLATFORM_PATH_BACKEND_H_
