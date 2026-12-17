#include "updater/update_controller.h"
#include "updater/update_platform.h"
#include "common/filesystem_utf8.h"

#include <nlohmann/json.hpp>
#include <stdexcept>

namespace crossdesk::updater {
namespace {
fs::path DownloadJob(const std::string& envelope, std::atomic<int>& progress,
                     const std::atomic<bool>& cancel) {
  const auto application = ExecutablePath();
  if (!SupportedInstallation(application)) throw std::runtime_error("Unsupported installation");
  const auto artifact = VerifyEnvelope(envelope, PublicKey(), PlatformKey(application), BuildVersion());
  const auto job = PrivateDirectory();
  try {
    WriteText(job / "request.json", nlohmann::json{
        {"application", PathUtf8(application)}, {"envelope", envelope},
        {"restart_arguments", RestartArguments()}}.dump());
    DownloadPackage(artifact, job / artifact.filename, progress, cancel);
    if (cancel) throw std::runtime_error("Update cancelled");
    // Relocate the coordinator so installation can replace the installed helper.
    const auto helper = job / HelperPath(application).filename();
    fs::copy_file(HelperPath(application), helper);
    fs::permissions(helper, fs::perms::owner_all);
    return job;
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(job, ignored);
    throw;
  }
}
}  // namespace

Controller::Controller(fs::path cache) : Controller(std::move(cache), {
    DownloadJob,
    [](const fs::path& job) {
      Launch(job / HelperPath(ExecutablePath()).filename(), {"--coordinate", PathUtf8(job)});
    },
#ifdef _WIN32
    [] { return RemoteSessionActive(ExecutablePath()); },
#else
    [] { return false; },
#endif
    [] { return MaintenanceActive(ExecutablePath()); }}) {}

Controller::Controller(fs::path cache, Actions actions)
    : cache_(std::move(cache)), actions_(std::move(actions)) {
  // A previous result survives a restart. Incomplete jobs are never replayed.
  try {
    const auto previous = PathFromUtf8(ReadText(cache_ / "last-update", 32768));
    if (!fs::exists(previous / "result.json")) {
      state_ = State::Failed;
      error_ = "The previous update was interrupted. Download and retry.\n" + PathUtf8(previous);
      return;
    }
    const auto result = nlohmann::json::parse(ReadText(previous / "result.json"));
    if (!result.value("success", false)) {
      state_ = State::Failed;
      error_ = result.value("error", std::string("Update did not complete")) +
               "\n" + PathUtf8(previous);
    } else if (fs::exists(previous / "started")) {
      // Retire receipts confirmed by older clients too, before temporary
      // storage is cleaned by the OS and a successful update looks interrupted.
      fs::remove(cache_ / "last-update");
    }
  } catch (const std::exception&) {}
}
void Controller::ConfirmStartup() {
  try {
    const auto previous = PathFromUtf8(ReadText(cache_ / "last-update", 32768));
#ifdef _WIN32
    if (!OwnedJobDirectory(previous)) return;
#endif
    const auto result = nlohmann::json::parse(ReadText(previous / "result.json"));
    if (!result.value("success", false)) return;
    const auto request = nlohmann::json::parse(ReadText(previous / "request.json"));
    const auto artifact = VerifyEnvelope(request.at("envelope").get<std::string>(), PublicKey(),
                                         PlatformKey(ExecutablePath()), "0.0.0");
    auto built = BuildVersion();
    if (!built.empty() && built[0] == 'v') built.erase(0, 1);
    if (artifact.version == built) {
      WriteText(previous / "started", "started\n");
      // Acknowledge the coordinator first. Successful startup no longer needs
      // a persistent pointer into a temporary job directory.
      fs::remove(cache_ / "last-update");
    }
  } catch (const std::exception&) {}
}
Controller::~Controller() {
  Cancel();
  if (pending_.valid()) {
    try {
      // Downloading never launches a helper. No other process owns this job yet.
      fs::remove_all(pending_.get());
    } catch (const std::exception&) {}
  }
}
bool Controller::Available(const std::string& envelope, const std::string& version) const {
  if (envelope.empty() || version.empty()) return false;
  if (!checked_ || checked_envelope_ != envelope) {
    checked_ = true;
    checked_envelope_ = envelope;
    verified_version_.clear();
    try {
      const auto application = ExecutablePath();
      if (!SupportedInstallation(application)) return false;
      verified_version_ = VerifyEnvelope(envelope, PublicKey(), PlatformKey(application),
                                         BuildVersion()).version;
    } catch (const std::exception&) { return false; }
  }
  return verified_version_ == version;
}
void Controller::Start(const std::string& envelope) {
  if (busy() || state_ == State::Ready) return;
  error_.clear();
  progress_ = 0;
  // Require a full quiet interval after the download, even if an unmirrored
  // host session ended immediately before the worker reported completion.
  idle_after_ = Clock::time_point::max();
  cancel_ = false;
  state_ = State::Downloading;
  try {
    pending_ = std::async(std::launch::async, [this, envelope] {
      return actions_.download(envelope, progress_, cancel_);
    });
  } catch (const std::exception& exception) {
    error_ = exception.what();
    state_ = State::Failed;
  }
}
bool Controller::Poll(bool sessions_busy, Clock::time_point now) {
  if (!busy()) return false;
  try {
    if (state_ == State::Downloading) {
      if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
      job_ = pending_.get();
      state_ = State::WaitingForIdle;
    }
    if (cancel_) throw std::runtime_error("Update cancelled");
    // Read readiness before checking the remote host: once ready, maintenance
    // excludes new host admissions until the coordinator releases it.
    const bool ready = state_ == State::Preparing && fs::is_directory(job_ / "ready");
    if (sessions_busy || actions_.remote_session()) {
      idle_after_ = Clock::time_point::max();
    } else if (idle_after_ == Clock::time_point::max()) {
      // Count from the first observed idle poll, even after sleep or a stalled UI.
      idle_after_ = now + std::chrono::seconds(5);
    }
    if (state_ == State::WaitingForIdle) {
      // Long sessions must not consume the helper's readiness timeout or
      // hold a maintenance lock that prevents the host from restarting.
      if (now < idle_after_) return false;
      actions_.launch(job_);
      deadline_ = now + std::chrono::minutes(5);
      state_ = State::Preparing;
      return false;
    }
    if (fs::exists(job_ / "result.json")) {
      const auto result = nlohmann::json::parse(ReadText(job_ / "result.json"));
      throw std::runtime_error(result.value("error", std::string("Update preparation failed")));
    }
    if (state_ == State::Deferring && !fs::exists(job_ / "defer")) {
      // Acknowledgment may have arrived while the GUI was asleep. Waiting
      // for the session to finish must not consume a preparation deadline.
      state_ = State::WaitingForIdle;
      return false;
    }
    if (now >= deadline_)
      throw std::runtime_error("Update helper did not become ready");
    if (state_ == State::Deferring) return false;
    if (now < idle_after_) {
      // A connection arrived during staging/authorization. Reuse the signed
      // download after the session ends, never commit this preparation.
      WriteText(job_ / "defer", "defer\n");
      deadline_ = now + std::chrono::minutes(5);
      state_ = State::Deferring;
    } else if (ready) {
      if (!actions_.maintenance() || fs::exists(job_ / "commit"))
        throw std::runtime_error("Update helper is no longer ready for handoff");
      // Either the coordinator withdraws readiness on timeout or the GUI
      // consumes it. A stale observation must never make the GUI exit alone.
      try {
        WriteText(cache_ / "last-update", PathUtf8(job_));
        fs::rename(job_ / "ready", job_ / "commit");
      } catch (...) {
        std::error_code ignored;
        fs::remove(cache_ / "last-update", ignored);
        throw;
      }
      state_ = State::Ready;
      return true;
    }
  } catch (const std::exception& exception) {
    const bool cancelled = cancel_.load();
    Cancel();
    error_ = exception.what();
    state_ = cancelled ? State::Idle : State::Failed;
    if (cancelled) error_.clear();
  }
  return false;
}
void Controller::Cancel() {
  cancel_ = true;
  if (state_ == State::WaitingForIdle) {
    std::error_code ignored;
    fs::remove_all(job_, ignored);
    job_.clear();
    state_ = State::Idle;
  } else if (state_ == State::Preparing || state_ == State::Deferring) {
    try { WriteText(job_ / "cancel", "cancel\n"); } catch (const std::exception&) {}
  }
}
}  // namespace crossdesk::updater
