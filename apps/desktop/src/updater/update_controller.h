/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UPDATE_CONTROLLER_H_
#define _UPDATE_CONTROLLER_H_

#include "updater/update_core.h"
#include <chrono>
#include <future>

namespace crossdesk::updater {
class Controller {
 public:
  using Clock = std::chrono::steady_clock;
  enum class State { Idle, Downloading, WaitingForIdle, Preparing, Deferring, Ready, Failed };
  // Keep the async worker, idle timer and on-disk handoff testable without
  // network access, elevation or an actual installer.
  struct Actions {
    std::function<fs::path(const std::string&, std::atomic<int>&, const std::atomic<bool>&)> download;
    std::function<void(const fs::path&)> launch;
    std::function<bool()> remote_session;
    std::function<bool()> maintenance;
  };
  explicit Controller(fs::path cache);
  Controller(fs::path cache, Actions actions);
  ~Controller();
  bool Available(const std::string& envelope, const std::string& version) const;
  void Start(const std::string& envelope);
  // The GUI owns session admission through the final idle check and commit.
  bool Poll(bool sessions_busy, Clock::time_point now = Clock::now());
  void Cancel();
  void ConfirmStartup();
  State state() const { return state_; }
  int progress() const { return progress_.load(); }
  const std::string& error() const { return error_; }
  bool waiting() const { return state_ == State::WaitingForIdle || state_ == State::Deferring; }
  bool busy() const { return state_ == State::Downloading || waiting() || state_ == State::Preparing; }
 private:
  fs::path cache_, job_;
  Actions actions_;
  State state_ = State::Idle;
  std::string error_;
  mutable std::string checked_envelope_;
  mutable bool checked_ = false;
  mutable std::string verified_version_;
  std::atomic<int> progress_{0};
  std::atomic<bool> cancel_{false};
  std::future<fs::path> pending_;
  Clock::time_point deadline_{}, idle_after_{};
};
}  // namespace crossdesk::updater

#endif
