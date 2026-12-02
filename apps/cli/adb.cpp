#include "adb_path.h"
#include <iostream>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <cerrno>
#include <system_error>
#endif

namespace crossdesk::cli {
#ifdef _WIN32
// Follow CommandLineToArgvW escaping, including trailing slashes before the closing quote.
static std::wstring Quote(const std::wstring& argument) {
  std::wstring result = L"\"";
  size_t slashes = 0;
  for (wchar_t c : argument) {
    if (c == L'\\') { ++slashes; continue; }
    result.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
    result += c;
    slashes = 0;
  }
  result.append(2 * slashes, L'\\');
  return result + L'"';
}
#endif

int RunBundledTool(int argc, char** argv, bool mcp, int skip) {
  std::vector<std::filesystem::path> args;
#ifdef _WIN32
  int count = 0;
  auto wide = CommandLineToArgvW(GetCommandLineW(), &count);
  if (!wide) throw std::runtime_error("Cannot read command line");
  for (int i = skip; i < count; ++i) args.emplace_back(wide[i]);
  LocalFree(wide);
#else
  for (int i = skip; i < argc; ++i) args.emplace_back(argv[i]);
#endif
  std::filesystem::path binary;
  size_t first = 0;
  if (mcp) {
    const auto directory = platform::GetBundledToolsDirectory();
#ifdef _WIN32
    binary = directory / "mcp" / "node.exe";
#else
    binary = directory / "mcp" / "node";
#endif
    args.insert(args.begin(), directory / "mcp" / "dist" / "main.js");
  } else {
    if (args.size() == 2 && args[0] == "--save-path") {
      const auto text = args[1].u8string();
      adb::Save(std::string(text.begin(), text.end()));
      return 0;
    }
    std::optional<std::filesystem::path> override_path;
    if (!args.empty() && args.front() == "--adb-path") {
      if (args.size() < 2) throw std::invalid_argument("--adb-path requires a path");
      override_path = args[1];
      first = 2;
    }
    binary = adb::Selected(override_path);
  }
#ifdef _WIN32
  std::wstring command = Quote(binary.native());
  for (; first < args.size(); ++first) command += L" " + Quote(args[first].native());
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(binary.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                      nullptr, nullptr, &startup, &process))
    throw std::system_error(GetLastError(), std::system_category(), "Cannot launch bundled tool");
  CloseHandle(process.hThread);
  DWORD status = 1;
  WaitForSingleObject(process.hProcess, INFINITE);
  GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);
  return static_cast<int>(status);
#else
  std::vector<char*> child{const_cast<char*>(binary.c_str())};
  for (; first < args.size(); ++first) child.push_back(const_cast<char*>(args[first].c_str()));
  child.push_back(nullptr);
  execv(binary.c_str(), child.data());
  throw std::system_error(errno, std::generic_category(), "Cannot launch bundled tool");
#endif
}
}  // namespace crossdesk::cli
