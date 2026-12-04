/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TRANSFER_NOTIFICATION_STATE_H_
#define _TRANSFER_NOTIFICATION_STATE_H_

#include <chrono>
#include <optional>

namespace crossdesk::transfer_notification {

struct Presentation {
  bool dismissed = false;
  bool result_seen = false;
  std::optional<std::chrono::steady_clock::time_point> finished_at;

  bool ShowNotification(bool browser_visible, bool result_presented,
                        bool finished = false,
                        std::chrono::steady_clock::time_point now =
                            std::chrono::steady_clock::now()) {
    // Start once on the terminal transition, including while the browser is
    // showing this task. Repeated progress snapshots must not extend its life.
    if (finished && !finished_at) finished_at = now;
    if (finished_at && now - *finished_at >= std::chrono::seconds(5))
      dismissed = true;
    // Hiding an active transfer is temporary. A result already presented in
    // the browser must not pop up again when that window closes.
    result_seen = result_seen || result_presented;
    return !dismissed && !result_seen && !browser_visible;
  }
};

}  // namespace crossdesk::transfer_notification

#endif
