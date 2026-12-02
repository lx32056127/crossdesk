#pragma once

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

#include "filesystem_utf8.h"
#include "platform/path_backend.h"
#include "private_file.h"
#ifndef _WIN32
#include <unistd.h>
#endif

namespace crossdesk::adb {
namespace fs = std::filesystem;

inline fs::path CheckedPath(const fs::path& path) {
  if (!path.is_absolute() || !fs::is_regular_file(path))
    throw std::runtime_error("ADB path must identify an existing absolute executable");
#ifdef _WIN32
  if (_wcsicmp(path.extension().c_str(), L".exe") != 0)
    throw std::runtime_error("ADB path must identify an .exe file");
#else
  if (access(path.c_str(), X_OK) != 0)
    throw std::runtime_error("ADB path is not executable");
#endif
  return path;
}

inline fs::path SettingFile() {
  return platform::GetConfigPath("CrossDesk") / "tools" / "adb-path";
}

inline std::string ConfiguredPath() {
  const auto file = SettingFile();
  if (fs::symlink_status(file).type() == fs::file_type::not_found) return {};
  return private_file::Read(file);
}

inline fs::path Selected(const std::optional<fs::path>& override_path = {}) {
  if (override_path) return CheckedPath(*override_path);
  const auto value = ConfiguredPath();
  if (!value.empty()) return CheckedPath(PathFromUtf8(value));
  const auto directory = platform::GetBundledToolsDirectory();
#ifdef _WIN32
  return CheckedPath(directory / "platform-tools" / "adb.exe");
#else
  return CheckedPath(directory / "platform-tools" / "adb");
#endif
}

inline void Save(const std::string& value) {
  if (!value.empty()) CheckedPath(PathFromUtf8(value));
  const auto file = SettingFile();
  fs::create_directories(file.parent_path().parent_path());
  private_file::EnsureDirectory(file.parent_path(), true);
  private_file::Write(file, value);
}
}  // namespace crossdesk::adb
