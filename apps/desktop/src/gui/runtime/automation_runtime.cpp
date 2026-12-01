// Asio must include Winsock 2 before gui_runtime.h pulls in windows.h.
#include "runtime/adb_inventory.h"
#include "runtime/sandbox_shell.h"
#include "runtime/gui_runtime.h"
#include <stream_names.h>
#include "screen_lock.h"
#include "adb_path.h"
#include "platform.h"
#include <SDL3/SDL_process.h>
#include <SDL3/SDL_platform.h>
#include <array>

namespace crossdesk {
std::string GuiRuntime::LabSessionKey(const std::string& id) {
  if (!IsAuthorizedController(id)) return {};
#ifdef _WIN32
  if (managed_host_frontend_ && id.rfind("lan/", 0) != 0) {
    std::lock_guard lock(local_host_state_mutex_);
    const auto it = local_controller_info_.find(id);
    if (it == local_controller_info_.end() || !it->second.contains("epoch")) return {};
    return std::to_string(it->second.at("epoch").get<uint64_t>());
  }
#endif
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  if (it == controller_trust_.end() || !it->second.secure || it->second.closing) return {};
  return it->second.nonce;
}
void GuiRuntime::HandleAutomation(const std::string& remote_id,
                                  const nlohmann::json& request) {
  using nlohmann::json;
  if (request.value("version", json{}) != 1 || !request.contains("id") ||
      !request["id"].is_number_unsigned() || request["id"].get<uint64_t>() == 0)
    return;
  const auto source = ControllerEvents(remote_id);
  if (!source || !source->DataAllowed()) return;
  const auto id = request["id"].get<uint64_t>();
  const auto reply = [this, remote_id, id, source](bool ok, json result) {
    const auto current = ControllerEvents(remote_id);
    if (current != source || !current->DataAllowed()) return;
    const auto message = json{{"type", "automation_result"}, {"version", 1},
        {"id", id}, {"ok", ok}, {ok ? "result" : "error", std::move(result)}}.dump();
    SendControllerData(remote_id, message.data(), message.size(), kControlStream);
  };
  try {
    const auto method = request.value("method", std::string{});
    if (method == "capabilities") {
      json capabilities{{"input_ack", true}, {"clipboard", true}, {"files", true}};
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
      capabilities["lab_diagnostics"] = true;
      capabilities["sandbox_shell"] = sandbox_shell::Available();
      capabilities["system"] = true;
      capabilities["desktop"] = true;
#endif
      reply(true, std::move(capabilities));
    } else if (method == "input") {
      RemoteAction action{};
      if (!request.contains("arguments") ||
          !action.from_json(request["arguments"].dump())) {
        reply(false, "INVALID_ARGUMENT");
        return;
      }
      const auto result = remote_input_.Push(remote_id, action,
          [reply](InputOutcome outcome) {
            reply(true, {{"state", InputOutcomeName(outcome)}});
          });
      FreeRemoteAction(action);
      if (result == RemoteInputDispatcher::Result::rejected ||
          result == RemoteInputDispatcher::Result::overflow)
        reply(false, "INPUT_REJECTED");
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    } else if (method == "desktop") {
      const auto arguments = request.at("arguments");
      if (!arguments.is_object()) { reply(false, "INVALID_ARGUMENT"); return; }
      std::lock_guard lock(automation_mutex_);
      if (automation_closing_ || automation_tasks_.size() >= 32) { reply(false, "BUSY"); return; }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      automation_tasks_.push_back([this, source, remote_id, arguments, reply, deadline] {
        if (std::chrono::steady_clock::now() > deadline) { reply(false, "REQUEST_EXPIRED"); return; }
        if (ControllerEvents(remote_id) != source || !IsAuthorizedController(remote_id)) return;
        try { reply(true, desktop_automation_.Execute(remote_id, arguments)); }
        catch (const std::exception& error) {
          const std::string code = error.what();
          reply(false, !code.empty() && code.size() <= 64 && code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_") == std::string::npos
              ? code : "UI_AUTOMATION_FAILED");
        }
      });
#endif
    } else if (method == "sandbox_shell") {
      const auto key = LabSessionKey(remote_id);
      if (key.empty()) { reply(false, "SECURE_SESSION_REQUIRED"); return; }
      if (unattended_host_) { reply(false, "USER_SESSION_REQUIRED"); return; }
      const auto args = request.at("arguments");
      const auto active = [this, remote_id, key] { return LabSessionKey(remote_id) == key; };
      std::lock_guard lock(automation_mutex_);
      if (automation_closing_ || automation_tasks_.size() >= 32) { reply(false, "BUSY"); return; }
      const auto expires = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      automation_tasks_.push_back([this, active, reply, args, expires] {
        if (!active()) return;
        if (std::chrono::steady_clock::now() >= expires) { reply(false, "REQUEST_EXPIRED"); return; }
        if (poll_lab_diagnostic_) { reply(false, "BUSY"); return; }
        try { poll_lab_diagnostic_ = sandbox_shell::Start(args, active, reply); }
        catch (const nlohmann::json::exception&) { reply(false, "INVALID_ARGUMENT"); }
        catch (const std::exception& error) { reply(false, error.what()); }
      });
    } else if (method == "lab_diagnostics") {
      const auto op = request.at("arguments").at("operation").get<std::string>();
      const auto key = LabSessionKey(remote_id);
      if (key.empty()) { reply(false, "SECURE_SESSION_REQUIRED"); return; }
      if (op == "status" || op == "hostname") {
        reply(true, {{"connected",true},{"hostname",GetHostName()},{"platform",SDL_GetPlatform()}});
        return;
      }
      const bool inventory = op == "adb_wire_version" || op == "adb_wire_devices" || op == "adb_wire_long";
      if (!inventory && op != "adb_version" && op != "adb_devices") { reply(false, "INVALID_ARGUMENT"); return; }
      if (unattended_host_) { reply(false, "USER_SESSION_REQUIRED"); return; }
      std::lock_guard lock(automation_mutex_);
      if (automation_closing_ || automation_tasks_.size() >= 32) { reply(false, "BUSY"); return; }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      automation_tasks_.push_back([this, key, remote_id, op, inventory, reply, deadline] {
        if (LabSessionKey(remote_id) != key) return;
        if (poll_lab_diagnostic_) { reply(false, "BUSY"); return; }
        if (std::chrono::steady_clock::now() >= deadline) { reply(false, "REQUEST_EXPIRED"); return; }
        try {
          if (inventory) {
            auto query = std::make_shared<adb::InventoryQuery>(op);
            poll_lab_diagnostic_ = [this, key, remote_id, query, reply, deadline] {
              if (LabSessionKey(remote_id) != key) return true;
              if (std::chrono::steady_clock::now() >= deadline) { reply(false, "REQUEST_EXPIRED"); return true; }
              if (!query->Poll()) return false;
              if (query->Succeeded()) reply(true, {{"wire_hex",query->WireHex()}});
              else reply(false, "ADB_SERVER_UNAVAILABLE");
              return true;
            };
            return;
          }
          const auto path = adb::Selected().u8string();
          std::string binary(path.begin(), path.end());
          const char* argv[] = {binary.c_str(), op == "adb_version" ? "version" : "devices",
                                op == "adb_devices" ? "-l" : nullptr, nullptr};
          auto cleanup = [](SDL_Process* p) {
            if (!p) return;
            if (!SDL_WaitProcess(p, false, nullptr)) SDL_KillProcess(p, true);
            SDL_DestroyProcess(p);
          };
          std::shared_ptr<SDL_Process> process(SDL_CreateProcess(argv, true), cleanup);
          if (!process) { reply(false, "ADB_START_FAILED"); return; }
          if (auto* input = SDL_GetProcessInput(process.get())) SDL_CloseIO(input);
          poll_lab_diagnostic_ = [this, key, remote_id, reply, deadline, process,
                                  output = std::string{}]() mutable {
            if (LabSessionKey(remote_id) != key) return true;
            if (std::chrono::steady_clock::now() >= deadline) { reply(false, "REQUEST_EXPIRED"); return true; }
            std::array<char,4096> bytes;
            auto* stream = SDL_GetProcessOutput(process.get());
            const auto size = SDL_ReadIO(stream, bytes.data(), bytes.size());
            output.append(bytes.data(), size);
            if (output.size() > 32768) { reply(false, "OUTPUT_LIMIT"); return true; }
            if (size) return false;
            int status = 0;
            if (!SDL_WaitProcess(process.get(), false, &status)) return false;
            reply(true, {{"exitCode",status},{"output",output}});
            return true;
          };
        } catch (...) { reply(false, "ADB_PATH_UNAVAILABLE"); }
      });
    } else if (method == "system") {
      const auto operation = request.at("arguments").at("operation").get<std::string>();
      if (operation != "status" && operation != "lock" && operation != "send_sas") {
        reply(false, "INVALID_ARGUMENT");
        return;
      }
      std::lock_guard lock(automation_mutex_);
      if (automation_closing_ || automation_tasks_.size() >= 32) { reply(false, "BUSY"); return; }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      automation_tasks_.push_back([this, source, remote_id, operation, reply, deadline] {
        if (std::chrono::steady_clock::now() > deadline) { reply(false, "REQUEST_EXPIRED"); return; }
        if (ControllerEvents(remote_id) != source || !IsAuthorizedController(remote_id)) return;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
        if (operation == "status") {
          const auto state = QueryScreenLock();
          json result{{"lock_state", state == ScreenLockState::locked ? "locked"
              : state == ScreenLockState::unlocked ? "unlocked" : "unknown"}};
#ifdef _WIN32
          result["interactive_stage"] = WindowsInputStage();
          result["service_available"] = local_service_available_.load();
          result["send_sas_available"] = local_service_available_.load();
#else
          result["send_sas_available"] = false;
#endif
          reply(true, std::move(result));
        } else if (operation == "lock") {
          reply(true, {{"accepted", LockScreen()}});
        } else {
#ifdef _WIN32
          if (!local_service_available_.load()) { reply(false, "SERVICE_UNAVAILABLE"); return; }
          pending_windows_service_sas_.store(true);
          reply(true, {{"accepted", true}, {"state", "queued"}});
#else
          reply(false, "UNSUPPORTED_OPERATION");
#endif
        }
#else
        reply(false, "UNSUPPORTED_OPERATION");
#endif
      });
    } else {
      reply(false, "UNSUPPORTED_OPERATION");
    }
  } catch (...) {
    reply(false, "INVALID_ARGUMENT");
  }
}

void GuiRuntime::ProcessAutomationRequests() {
  if (poll_lab_diagnostic_ && poll_lab_diagnostic_()) poll_lab_diagnostic_ = {};
  std::function<void()> task;
  {
    std::lock_guard lock(automation_mutex_);
    if (automation_tasks_.empty() || automation_closing_) return;
    task = std::move(automation_tasks_.front());
    automation_tasks_.pop_front();
  }
  try { task(); } catch (...) {}
}
} // namespace crossdesk
