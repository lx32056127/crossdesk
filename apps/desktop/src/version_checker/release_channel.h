#pragma once

#include <string>

namespace crossdesk::release_channel {
inline constexpr char origin[] = "https://github.com";
inline constexpr char releases[] = "https://github.com/lx32056127/crossdesk/releases";
inline constexpr char manifest_path[] =
    "/lx32056127/crossdesk/releases/download/update-channel/version.json";

inline std::string PackageUrl(const std::string& version, const std::string& filename) {
  return std::string(releases) + "/download/v" + version + "/" + filename;
}
}  // namespace crossdesk::release_channel
