#include "runtime/sandbox_shell.h"
#include "platform/path_backend.h"
#include <SDL3/SDL_process.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace crossdesk::sandbox_shell {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
struct Runtime {
  std::filesystem::path directory = platform::GetBundledToolsDirectory() / "mcp";
#ifdef _WIN32
  std::filesystem::path node = directory / "node.exe";
#else
  std::filesystem::path node = directory / "node";
#endif
  std::filesystem::path runner = directory / "dist" / "sandbox-runner.mjs";
};

std::string Utf8(const std::filesystem::path& p) {
  const auto value = p.u8string();
  return {value.begin(), value.end()};
}

void Stop(SDL_Process* process) {
  if (!SDL_WaitProcess(process, false, nullptr)) SDL_KillProcess(process, true);
  SDL_DestroyProcess(process);
}

std::shared_ptr<SDL_Process> Spawn() {
  const Runtime runtime;
  const auto binary = Utf8(runtime.node);
  const auto runner = Utf8(runtime.runner);
  const char* argv[] = {binary.c_str(), "--permission", "--no-addons",
      "--no-experimental-fetch", "--wasm-max-mem-pages=1024", "--max-old-space-size=64",
      runner.c_str(), nullptr};
  const auto props = SDL_CreateProperties();
  auto env = SDL_CreateEnvironment(false);
  // In particular do not inherit NODE_OPTIONS, preload variables or credentials.
#ifdef _WIN32
  // Windows' cryptographic RNG needs the system directory when Node starts.
  const char* system_root = SDL_getenv("SystemRoot");
  if (env && (!system_root || !SDL_SetEnvironmentVariable(env, "SystemRoot", system_root, true))) {
    SDL_DestroyEnvironment(env);
    env = nullptr;
  }
#endif
  const bool configured = props && env &&
      SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env) &&
      SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv) &&
      SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP) &&
      SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP) &&
      SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
  SDL_Process* child = configured ? SDL_CreateProcessWithProperties(props) : nullptr;
  if (env) SDL_DestroyEnvironment(env);
  if (props) SDL_DestroyProperties(props);
  if (!child) throw std::runtime_error("SANDBOX_START_FAILED");
  return {child, Stop};
}
}

bool Available() {
  std::error_code error;
  const Runtime runtime;
  return runtime.directory.is_absolute() && std::filesystem::is_regular_file(runtime.node, error) &&
      std::filesystem::is_regular_file(runtime.runner, error);
}

std::function<bool()> Start(const Json& args, std::function<bool()> active,
                            std::function<void(bool, Json)> reply) {
  const auto command = args.at("command").get<std::string>();
  const auto cwd = args.value("workdir", std::string("/work"));
  const auto timeout = args.value("timeoutSec", 10);
  if (command.empty() || command.size() > 8192 || command.find('\0') != std::string::npos ||
      cwd.empty() || cwd.front() != '/' || cwd.size() > 512 || cwd.find('\0') != std::string::npos ||
      timeout < 1 || timeout > 30) throw std::invalid_argument("INVALID_ARGUMENT");
  if (!Available()) throw std::runtime_error("SANDBOX_UNAVAILABLE");
  auto request = Json{{"command",command},{"workdir",cwd},{"timeoutSec",timeout}}.dump();
  auto child = Spawn();
  const auto deadline = Clock::now() + std::chrono::seconds(timeout);
  return [child, request = std::move(request), offset = size_t{0}, output = std::string{},
          input = SDL_GetProcessInput(child.get()), stream = SDL_GetProcessOutput(child.get()),
          deadline, active = std::move(active), reply = std::move(reply)]() mutable {
    if (!active()) return true;
    if (Clock::now() >= deadline) { reply(false, "SANDBOX_TIMEOUT"); return true; }
    if (!stream) { reply(false, "SANDBOX_IO_FAILED"); return true; }
    if (input) {
      offset += SDL_WriteIO(input, request.data() + offset, request.size() - offset);
      if (offset == request.size()) { SDL_CloseIO(input); input = nullptr; }
      else if (SDL_GetIOStatus(input) == SDL_IO_STATUS_ERROR) { reply(false, "SANDBOX_IO_FAILED"); return true; }
    }
    std::array<char, 8192> bytes;
    while (const auto n = SDL_ReadIO(stream, bytes.data(), bytes.size())) {
      output.append(bytes.data(), n);
      if (output.size() > 60000) { reply(false, "OUTPUT_LIMIT"); return true; }
    }
    if (SDL_GetIOStatus(stream) == SDL_IO_STATUS_ERROR) { reply(false, "SANDBOX_IO_FAILED"); return true; }
    if (SDL_GetIOStatus(stream) != SDL_IO_STATUS_EOF) return false;
    int status = 0;
    if (!SDL_WaitProcess(child.get(), false, &status)) return false;
    auto result = Json::parse(output, nullptr, false);
    if (status != 0 || !result.is_object() || !result.contains("exitCode")) {
      reply(false, "SANDBOX_EXEC_FAILED"); return true;
    }
    reply(true, std::move(result));
    return true;
  };
}
}  // namespace crossdesk::sandbox_shell
