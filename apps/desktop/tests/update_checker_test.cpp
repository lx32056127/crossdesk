#include "update_checker.h"
#include "updater/update_controller.h"

#include <atomic>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using crossdesk::UpdateChecker;
using crossdesk::VersionInfo;
using Status = UpdateChecker::Status;
using TimePoint = UpdateChecker::TimePoint;

bool Expect(const char* name, bool condition) {
  if (!condition) {
    std::cerr << "Failed: " << name << '\n';
  }
  return condition;
}

bool Complete(UpdateChecker& checker, TimePoint now) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < deadline) {
    if (checker.Poll(now)) {
      return true;
    }
    std::this_thread::sleep_for(1ms);
  }
  return Expect("worker finishes without blocking UI polling", false);
}

bool TestAsyncAndSchedule() {
  std::promise<void> release;
  const auto gate = release.get_future().share();
  std::promise<void> started;
  auto started_future = started.get_future();
  std::atomic<int> calls{0};
  UpdateChecker checker("1.0.0", [&]() -> std::optional<VersionInfo> {
    if (++calls == 1) {
      started.set_value();
      gate.wait();
    }
    return VersionInfo{"1.0.0"};
  });
  const TimePoint now{};
  bool ok = Expect("initial state has no result", !checker.latest());
  checker.Poll(now);
  ok &= Expect("startup check starts asynchronously",
               checker.status() == Status::Checking &&
                   started_future.wait_for(5s) == std::future_status::ready);
  ok &= Expect("manual request shares running startup check",
               !checker.RequestCheck(now));
  checker.Poll(now + 8h);
  ok &= Expect("overdue timer cannot overlap active request", calls == 1);
  release.set_value();
  ok &= Complete(checker, now);
  ok &= Expect(
      "successful current version result",
      checker.status() == Status::UpToDate && !checker.update_available());
  checker.Poll(now + 6h - 1ms);
  ok &=
      Expect("no check before six hours", checker.status() == Status::UpToDate);
  checker.Poll(now + 6h);
  ok &= Complete(checker, now + 6h);
  ok &= Expect("periodic check runs once", calls == 2);
  // Simulate the process receiving no ticks while the machine is asleep.
  checker.Poll(now + 20h);
  ok &= Complete(checker, now + 20h);
  ok &= Expect("wake starts one overdue check without replaying missed checks",
               calls == 3);
  ok &= Expect("manual check bypasses six-hour interval",
               checker.RequestCheck(now + 20h + 1min));
  ok &= Complete(checker, now + 20h + 1min);
  checker.Stop();
  checker.Poll(now + 48h);
  ok &= Expect("stopped checker cannot restart",
               !checker.RequestCheck(now + 48h) && calls == 4);
  return ok;
}

bool TestRetryAndCachedResult() {
  int calls = 0;
  UpdateChecker checker(
      "1.3.5-1-20260529", [&]() -> std::optional<VersionInfo> {
        ++calls;
        if (calls <= 4 || calls == 7) {
          return std::nullopt;
        }
        if (calls == 5) {
          return VersionInfo{"1.3.5", "Patch release", "Fixes", "2026-05-29",
                             2};
        }
        if (calls == 6) {
          throw std::runtime_error("simulated network failure");
        }
        return VersionInfo{"1.3.5", "", "", "", 1};
      });
  TimePoint now{};
  checker.Poll(now);
  bool ok = Complete(checker, now);
  ok &= Expect("startup failure is not up to date",
               checker.status() == Status::Failed && !checker.latest());
  for (const auto delay : {5min, 30min, 60min, 60min}) {
    checker.Poll(now + delay - 1ms);
    ok &= Expect("failure does not retry early",
                 checker.status() == Status::Failed);
    now += delay;
    checker.Poll(now);
    ok &= Complete(checker, now);
  }
  ok &= Expect("metadata patch detects update after retries",
               checker.status() == Status::Available &&
                   checker.update_available() && calls == 5);
  checker.RequestCheck(now + 1min);
  now += 1min;
  ok &= Complete(checker, now);
  ok &= Expect("exception is a failure and preserves previous update details",
               checker.status() == Status::Failed &&
                   checker.update_available() && checker.latest() &&
                   checker.latest()->release_name == "Patch release" &&
                   checker.latest()->release_notes == "Fixes" &&
                   checker.latest()->patch == 2);
  checker.Poll(now + 5min - 1ms);
  ok &= Expect("successful check resets backoff",
               checker.status() == Status::Failed);
  now += 5min;
  checker.Poll(now);
  ok &= Complete(checker, now);
  ok &= Expect("retry is due five minutes after failure", calls == 7);
  checker.RequestCheck(now + 1min);
  ok &= Complete(checker, now + 1min);
  ok &= Expect("new successful result replaces stale metadata",
               checker.status() == Status::UpToDate &&
                   !checker.update_available() &&
                   checker.latest()->release_notes.empty() &&
                   checker.latest()->patch == 1);
  return ok;
}

bool TestStopDuringFetch() {
  std::atomic<bool> finished{false};
  UpdateChecker checker("1.0.0", [&]() -> std::optional<VersionInfo> {
    std::this_thread::sleep_for(10ms);
    finished = true;
    return VersionInfo{"2.0.0"};
  });
  checker.RequestCheck();
  checker.Stop();
  return Expect("shutdown joins the worker and discards pending UI results",
                finished && !checker.Poll() && !checker.latest() &&
                    !checker.RequestCheck());
}

using crossdesk::updater::Controller;
using crossdesk::updater::WriteText;
using State = Controller::State;
namespace fs = std::filesystem;

struct UpdateJob {
  fs::path cache = fs::temp_directory_path() / ("crossdesk-test-" + crossdesk::updater::RandomId());
  fs::path job = cache / "job";
  int downloads = 0, launches = 0;
  bool remote = false, maintenance = false, withdraw_ready = false;

  UpdateJob() {
    if (!fs::create_directory(cache)) throw std::runtime_error("Cannot create test cache");
  }
  ~UpdateJob() {
    std::error_code ignored;
    fs::remove_all(cache, ignored);
  }
  Controller::Actions Actions() {
    return {
        [this](const std::string& envelope, std::atomic<int>& progress, const std::atomic<bool>&) {
          ++downloads;
          if (envelope != "confirmed" || !fs::create_directory(job))
            throw std::runtime_error("Unexpected download");
          WriteText(job / "package", "checked");
          progress = 100;
          return job;
        },
        [this](const fs::path& path) {
          if (path != job || !fs::exists(job / "package") || fs::exists(job / "defer"))
            throw std::runtime_error("Invalid preparation");
          ++launches;
        },
        [this] { return remote; },
        [this] {
          if (withdraw_ready) fs::remove(job / "ready");
          return maintenance;
        }};
  }
};

bool FinishDownload(Controller& controller, bool busy) {
  const auto deadline = Controller::Clock::now() + 5s;
  while (controller.state() == State::Downloading && Controller::Clock::now() < deadline) {
    if (controller.Poll(busy, {})) return false;
    std::this_thread::sleep_for(1ms);
  }
  return Expect("download worker completed", controller.state() != State::Downloading);
}

bool TestIdleHandoff() {
  UpdateJob fixture;
  Controller controller(fixture.cache, fixture.Actions());
  const Controller::Clock::time_point start{};
  controller.Start("confirmed");
  controller.Start("duplicate");
  if (!FinishDownload(controller, true)) return false;
  bool ok = Expect("download finishes during a session without starting the helper",
      controller.waiting() && controller.progress() == 100 && fixture.launches == 0);
  fixture.remote = true;
  ok &= Expect("a separate host can stay busy for hours without timing out",
      !controller.Poll(false, start + 12h) && controller.waiting() && !fixture.launches);
  fixture.remote = false;
  const auto idle = start + 13h;
  ok &= Expect("require five observed idle seconds, including after sleep",
      !controller.Poll(false, idle) && !controller.Poll(false, idle + 5s - 1ms) &&
      !fixture.launches && !controller.Poll(false, idle + 5s) &&
      controller.state() == State::Preparing && fixture.launches == 1);
  fixture.maintenance = true;
  fs::create_directory(fixture.job / "ready");
  fixture.remote = true;
  ok &= Expect("a new host session wins even if readiness was already published",
      !controller.Poll(false, idle + 6s) && controller.state() == State::Deferring &&
      fs::exists(fixture.job / "defer") && !fs::exists(fixture.job / "commit") &&
      !fs::exists(fixture.cache / "last-update"));
  fixture.remote = false;
  controller.Start("duplicate");
  ok &= Expect("do not race the previous helper while it is releasing maintenance",
      !controller.Poll(false, idle + 7s) && !controller.Poll(false, idle + 14s) &&
      fixture.launches == 1 && controller.state() == State::Deferring);
  fs::remove(fixture.job / "ready");
  fixture.maintenance = false;
  fs::remove(fixture.job / "defer");
  ok &= Expect("reuse the signed package once the previous helper has stopped",
      !controller.Poll(false, idle + 15s) && controller.waiting() &&
      !controller.Poll(false, idle + 16s) && fixture.launches == 2 && fixture.downloads == 1);
  fixture.maintenance = true;
  fs::create_directory(fixture.job / "ready");
  ok &= Expect("handoff consumes readiness and requests exactly one GUI exit",
      controller.Poll(false, idle + 17s) && controller.state() == State::Ready &&
      !controller.Poll(false, idle + 18s) && fs::is_directory(fixture.job / "commit") &&
      !fs::exists(fixture.job / "ready") && crossdesk::updater::ReadText(fixture.cache / "last-update") ==
          crossdesk::updater::PathUtf8(fixture.job));
  controller.Start("duplicate");
  return Expect("no replay after commit", controller.state() == State::Ready && fixture.downloads == 1) && ok;
}

bool TestDownloadBoundary() {
  UpdateJob fixture;
  const Controller::Clock::time_point start{};
  std::promise<void> release;
  auto actions = fixture.Actions();
  actions.download = [download = actions.download, gate = release.get_future().share()](
      const auto& envelope, auto& progress, const auto& cancel) {
    gate.wait();
    return download(envelope, progress, cancel);
  };
  Controller controller(fixture.cache, std::move(actions));
  controller.Start("confirmed");
  fixture.remote = true;
  controller.Poll(false, start);
  fixture.remote = false;
  release.set_value();
  if (!FinishDownload(controller, false)) return false;
  return Expect("a host disconnect at download completion cannot bypass the idle interval",
      controller.waiting() && !controller.Poll(false, start + 4999ms) && fixture.launches == 0 &&
      !controller.Poll(false, start + 5s) && fixture.launches == 1);
}

bool TestCancelledUpdates() {
  bool ok = true;
  for (const auto state : {State::Downloading, State::WaitingForIdle, State::Preparing, State::Deferring}) {
    UpdateJob fixture;
    Controller controller(fixture.cache, fixture.Actions());
    controller.Start("confirmed");
    if (state != State::Downloading && !FinishDownload(controller, state == State::WaitingForIdle)) return false;
    const auto prepared = Controller::Clock::time_point{} + 5s;
    if (state == State::Preparing || state == State::Deferring) controller.Poll(false, prepared);
    if (state == State::Deferring) controller.Poll(true, prepared);
    ok &= Expect("cancel from the intended state", controller.state() == state);
    controller.Cancel();
    if (!FinishDownload(controller, false)) return false;
    ok &= Expect("cancel never requests exit or leaves a startup receipt",
        !controller.Poll(false, prepared) && controller.state() == State::Idle && controller.error().empty() &&
        !fs::exists(fixture.cache / "last-update") && !fs::exists(fixture.job / "commit"));
    ok &= Expect("only the current owner cleans up the package",
        fixture.launches ? fs::exists(fixture.job / "cancel") : !fs::exists(fixture.job));
  }
  return ok;
}

bool TestFailedPreparation() {
  enum Failure { lost_lock, withdrawn, timeout, helper_error };
  bool ok = true;
  for (const auto failure : {lost_lock, withdrawn, timeout, helper_error}) {
    UpdateJob fixture;
    Controller controller(fixture.cache, fixture.Actions());
    controller.Start("confirmed");
    if (!FinishDownload(controller, false)) return false;
    const auto prepared = Controller::Clock::time_point{} + 5s;
    controller.Poll(false, prepared);
    fixture.maintenance = failure != lost_lock;
    fixture.withdraw_ready = failure == withdrawn;
    if (failure == helper_error) WriteText(fixture.job / "result.json", R"({"error":"denied"})");
    else fs::create_directory(fixture.job / "ready");
    const auto now = prepared + (failure == timeout ? 5min : 0min);
    ok &= Expect("failed, late or withdrawn readiness leaves the current GUI running",
        !controller.Poll(false, now) && controller.state() == State::Failed &&
        !controller.error().empty() && fs::exists(fixture.job / "cancel") &&
        !fs::exists(fixture.cache / "last-update") && !fs::exists(fixture.job / "commit"));
  }
  return ok;
}

}  // namespace

int main() {
  bool ok = TestAsyncAndSchedule();
  ok &= TestRetryAndCachedResult();
  ok &= TestStopDuringFetch();
  ok &= TestIdleHandoff();
  ok &= TestDownloadBoundary();
  ok &= TestCancelledUpdates();
  ok &= TestFailedPreparation();
  return ok ? 0 : 1;
}
