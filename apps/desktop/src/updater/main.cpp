#include "updater/update_core.h"
#include "updater/update_platform.h"
#include "platform/single_instance.h"

#include <nlohmann/json.hpp>
#include <chrono>
#include <future>
#include <iostream>
#include <optional>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")
#endif

namespace crossdesk::updater {
namespace {
struct Request {
  fs::path application;
  Artifact artifact;
  std::vector<std::string> restart_arguments;
};
Request ReadRequest(const fs::path& job) {
  const auto request = nlohmann::json::parse(ReadText(job / "request.json"));
  const auto requested = fs::u8path(request.at("application").get<std::string>());
#ifdef _WIN32
  // Do not derive a privileged backup or /D target from a caller's alias.
  const auto application = fs::canonical(requested);
#else
  const auto& application = requested;
#endif
  if (!SupportedInstallation(application)) throw std::runtime_error("Invalid installation destination");
  const auto artifact = VerifyEnvelope(request.at("envelope").get<std::string>(), PublicKey(),
                                       PlatformKey(application), BuildVersion());
  return {application, artifact,
          request.value("restart_arguments", std::vector<std::string>{})};
}

void WaitForCommit(const fs::path& job) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
  while (true) {
    if (fs::exists(job / "cancel") || fs::exists(job / "defer"))
      throw std::runtime_error("Update cancelled or deferred before application exit");
    if (fs::exists(job / "coordinator-ready")) return;
    if (std::chrono::steady_clock::now() >= deadline)
      throw std::runtime_error("Application did not confirm update installation");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

int Install(const fs::path& job) {
  if (!IsPrivileged()) return 2;
  fs::path stage;
  int result = 1;
#ifdef _WIN32
  std::shared_ptr<void> maintenance;
#endif
  try {
    const auto request = ReadRequest(job);
    stage = PrivateDirectory();
    const auto package = stage / request.artifact.filename;
#ifndef _WIN32
    std::optional<MaintenanceLock> maintenance;
#endif
    ExecuteInstall({
        [&] {
          // A privileged installer never executes the caller's writable file.
          // Copy into private storage, then verify the exact copy being installed.
          CopyPackage(job / request.artifact.filename, package, request.artifact);
#ifdef _WIN32
          BackupRuntime(stage, request.application);
#endif
        },
        [&] {
          // Complete authorization and verify the private copy while the GUI
          // is still running. Never exit to wait for an unseen UAC prompt.
          if (fs::exists(job / "cancel") || fs::exists(job / "defer"))
            throw std::runtime_error("Update cancelled or deferred before application exit");
#ifdef _WIN32
          // The coordinator takes maintenance only when staging has completed.
          if (!fs::create_directory(job / "staged"))
            throw std::runtime_error("Update was already staged");
#else
          maintenance.emplace(request.application);
          if (!fs::create_directory(job / "ready"))
            throw std::runtime_error("Update readiness was already published");
#endif
          WaitForCommit(job);
          if (!fs::is_directory(job / "commit"))
            throw std::runtime_error("Application did not commit the update");
#ifdef _WIN32
          maintenance = PinMaintenance(request.application);
#endif
          WaitForApplicationExit(request.application);
        },
        [&] { InstallPackage(package, request.application); }});
    result = 0;
#ifdef _WIN32
  } catch (const WindowsInstallError& error) {
    std::cerr << error.what() << '\n';
    // Do not run a partial runtime or discard its private backup.
    if (error.code != kRuntimeRestored) return error.code;
    result = error.code;
#endif
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
  }
  try {
    RestoreServices();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    result = 1;
  }
  if (!stage.empty()) {
    std::error_code ignored;
    fs::remove_all(stage, ignored);
  }
  return result;
}

int Coordinate(const fs::path& job) {
  fs::path application;
  std::vector<std::string> restart_arguments;
  bool committed = false;
  bool success = false;
  bool exited = false;
  std::string error;
  platform::SingleInstanceGuard client;
  platform::SingleInstanceGuard launcher;
#ifdef _WIN32
  std::optional<MaintenanceLock> maintenance;
  bool restart_safe = true;
#endif
  std::future<int> elevated;
  try {
    const auto request = ReadRequest(job);
    application = request.application;
    restart_arguments = request.restart_arguments;
    auto pinned = PinHelper(ExecutablePath());
    {
      VerifyPackage(job / request.artifact.filename, request.artifact);
      if (fs::exists(job / "cancel") || fs::exists(job / "defer"))
        throw std::runtime_error("Update cancelled or deferred before authorization");
#ifdef _WIN32
      // The installed GUI already runs as administrator. Only a manual,
      // unprivileged caller needs elevation; both paths use the same handshake.
      elevated = std::async(std::launch::async, [job] {
        return IsPrivileged() ? Install(job) : RunElevated(ExecutablePath(), job);
      });
#else
      elevated = std::async(std::launch::async, RunElevated, HelperPath(application), job);
#endif
      while (!fs::exists(job / "commit")) {
#ifdef _WIN32
        if (!maintenance && fs::exists(job / "staged") && !fs::exists(job / "defer") &&
            !fs::exists(job / "cancel")) {
          maintenance.emplace(application);
          if (!fs::create_directory(job / "ready"))
            throw std::runtime_error("Update readiness was already published");
        }
#endif
        if (elevated.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
          // Race the GUI's atomic ready -> commit rename. If it won, it may
          // already be exiting; still take the launch guards and restart it.
          fs::remove(job / "ready");
          if (fs::exists(job / "commit")) break;
          throw std::runtime_error("Update preparation failed or authorization was cancelled (code " +
                                   std::to_string(elevated.get()) + ")");
        }
      }
      committed = true;
      const auto exit_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
      while (true) {
        std::string lease_error;
        const auto client_result = client.TryAcquire(platform::InstanceRole::kClient, lease_error);
        const auto launcher_result = launcher.TryAcquire(platform::InstanceRole::kLauncher, lease_error);
        if (client_result == platform::InstanceResult::kError ||
            launcher_result == platform::InstanceResult::kError)
          throw std::runtime_error("Cannot wait for application exit: " + lease_error);
        if (client_result == platform::InstanceResult::kAcquired &&
            launcher_result == platform::InstanceResult::kAcquired) break;
        if (std::chrono::steady_clock::now() >= exit_deadline)
          throw std::runtime_error("CrossDesk did not exit; no files were installed");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      exited = true;
      // Hold the initiating user's launch guards through the result receipt.
      WriteText(job / "coordinator-ready", "ready\n");
      const int code = elevated.get();
#ifdef _WIN32
      if (code == kInstallerNotStopped) {
        restart_safe = false;  // Never launch over a potentially active installer.
        throw std::runtime_error("Installer shutdown was not confirmed. Check the installation before restarting CrossDesk.");
      }
      if (code == kRuntimeRestoreFailed) {
        restart_safe = false;
        throw std::runtime_error("The previous CrossDesk runtime could not be fully restored. Repair the installation.");
      }
      if (code == kRuntimeRestored)
        throw std::runtime_error("The installer failed or timed out. The previous CrossDesk runtime was restored.");
#endif
      if (code != 0) throw std::runtime_error("Installation failed or authorization was cancelled (code " +
                                              std::to_string(code) + ")");
      success = true;
    }
  } catch (const std::exception& exception) { error = exception.what(); }
  if (elevated.valid()) {
    try { WriteText(job / "cancel", "cancel\n"); } catch (const std::exception&) {}
    elevated.wait();
  }
  if (!committed && fs::exists(job / "defer") && !fs::exists(job / "cancel")) {
    // A new session won the race with preparation. Leave the signed download
    // in place and acknowledge only after all preparation has stopped.
    fs::remove(job / "ready");
    fs::remove(job / "staged");
#ifdef _WIN32
    maintenance.reset();
#endif
    fs::remove(job / "defer");
    return 0;
  }
  try {
    WriteText(job / "result.json", nlohmann::json{{"success", success}, {"error", error}}.dump(2));
  } catch (const std::exception&) {}
#ifdef _WIN32
  maintenance.reset();
  if (!restart_safe) {
    exited = false;
  } else if (committed && !exited) {
    // Installation is cancelled, and the persistent host may accept sessions
    // again. Still relaunch the unchanged GUI if shutdown finishes late.
    const auto recovery_deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (std::chrono::steady_clock::now() < recovery_deadline) {
      std::string reason;
      if (client.TryAcquire(platform::InstanceRole::kClient, reason) == platform::InstanceResult::kAcquired &&
          launcher.TryAcquire(platform::InstanceRole::kLauncher, reason) == platform::InstanceResult::kAcquired) {
        exited = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  }
#endif
  client.Release();
  launcher.Release();
  if (committed && exited) {
    try {
      Restart(application, restart_arguments);
      if (success) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
        while (!fs::exists(job / "started") && std::chrono::steady_clock::now() < deadline)
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (!fs::exists(job / "started")) {
          success = false;
          WriteText(job / "result.json", nlohmann::json{{"success", false},
              {"error", "Installation finished but CrossDesk did not confirm startup. Check the host, network and service status."}}.dump(2));
        }
      }
    }
    catch (const std::exception& exception) {
      success = false;
      WriteText(job / "result.json", nlohmann::json{{"success", false},
          {"error", std::string("Could not restart CrossDesk: ") + exception.what()}}.dump(2));
    }
  }
  if (success || fs::exists(job / "cancel")) {
    // Keep request/result for diagnostics, remove the large download.
    std::error_code ignored;
    for (const auto& entry : fs::directory_iterator(job)) {
      if (entry.path().extension() == ".pkg" || entry.path().extension() == ".deb" ||
          (entry.path().extension() == ".exe" && entry.path() != ExecutablePath()))
        fs::remove(entry.path(), ignored);
    }
  }
  return success ? 0 : 1;
}
}  // namespace
}  // namespace crossdesk::updater

int main(int argc, char** argv) {
  using namespace crossdesk::updater;
  try {
    std::vector<std::string> args;
#ifdef _WIN32
    int count = 0;
    auto wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide) return 2;
    for (int i = 0; i < count; ++i) args.push_back(fs::path(wide[i]).u8string());
    LocalFree(wide);
    (void)argc; (void)argv;
#else
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);
#endif
    if (args.size() != 3) return 2;
    const auto job = fs::u8path(args[2]);
    if (!job.is_absolute() || fs::is_symlink(job) || !fs::is_directory(job)) return 2;
    if (args[1] == "--install") return Install(job);
    if (args[1] == "--coordinate" && OwnedJobDirectory(job)) return Coordinate(job);
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
  return 2;
}
