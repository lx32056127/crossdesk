#pragma once

#include "clipboard_file_promise.h"
#include <algorithm>
#include <map>
#include <set>
#include <string_view>

namespace crossdesk::clipboard_manifest {
inline constexpr size_t kMaxEntries = 512;
inline constexpr size_t kMaxBytes = 60000;
inline constexpr size_t kMaxPagedEntries = 16384;
inline constexpr size_t kMaxPagedBytes = 4 * 1024 * 1024;
inline constexpr size_t kPageBytes = 16 * 1024;
inline constexpr size_t kPageWindow = 4 * kPageBytes;

// A portable relative name, also safe in FILEDESCRIPTORW and on Windows NTFS.
// Reject aliases and streams rather than silently renaming the remote tree.
inline bool ValidName(std::string_view name, bool tree) {
  if (name.empty() || name.size() > 240) return false;
  size_t depth = 0;
  while (!name.empty()) {
    const auto slash = name.find('/');
    const auto part = name.substr(0, slash);
    if (++depth > 32 || part.empty() || part == "." || part == ".." ||
        part.back() == '.' || part.back() == ' ') return false;
    for (const auto c : part)
      if (static_cast<unsigned char>(c) < 32 || c == 127 || std::string_view("\\:*?\"<>|").find(c) != std::string_view::npos) return false;
    std::string stem(part.substr(0, part.find('.')));
    for (auto& c : stem) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9')) return false;
    if (slash == std::string_view::npos) return true;
    if (!tree || slash + 1 == name.size()) return false;
    name.remove_prefix(slash + 1);
  }
  return false;
}

inline bool Validate(const std::vector<ClipboardFilePromise::Entry>& entries, bool tree, bool paged = false) {
  if (entries.empty() || entries.size() > (tree ? (paged ? kMaxPagedEntries : kMaxEntries) : 128)) return false;
  std::set<uint32_t> ids;
  std::map<std::string, bool> paths;
  std::set<std::string> folded;
  uint64_t total = 0;
  for (const auto& entry : entries) {
    if (!entry.id || !ids.insert(entry.id).second || !ValidName(entry.name, tree) ||
        (!tree && entry.directory) || (entry.directory && entry.size) ||
        entry.size > INT64_MAX || entry.size > UINT64_MAX - total) return false;
    total += entry.size;
    auto key = entry.name;
    for (auto& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (!folded.insert(key).second) return false;
    const auto slash = entry.name.rfind('/');
    if (slash != std::string::npos) {
      const auto parent = paths.find(entry.name.substr(0, slash));
      if (parent == paths.end() || !parent->second) return false;
    }
    if (!paths.emplace(entry.name, entry.directory).second) return false;
  }
  return true;
}
}  // namespace crossdesk::clipboard_manifest
