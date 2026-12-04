// Exercises the vendor notification teardown without a driver or virtual pad.
#include <windows.h>
#include <ViGEm/Client.h>
#include "Internal.h"
#include <atomic>
#include <iostream>

int main() {
  for (int i = 0; i < 64; ++i) {
    auto* target = vigem_target_x360_alloc();
    if (!target) return 1;
    target->CancelNotificationThreadEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!target->CancelNotificationThreadEvent) return 2;
    struct Context { PVIGEM_TARGET target; std::atomic<bool> finished{false}; } context{target};
    target->X360NotificationThread = CreateThread(nullptr, 0, [](LPVOID data) -> DWORD {
      auto& context = *static_cast<Context*>(data);
      WaitForSingleObject(context.target->CancelNotificationThreadEvent, INFINITE);
      // Force unregister to wait beyond setting the cancellation event.
      Sleep(2);
      context.finished = true;
      return 0;
    }, &context, 0, nullptr);
    if (!target->X360NotificationThread) return 3;
    vigem_target_x360_unregister_notification(target);
    if (!context.finished || target->X360NotificationThread || target->CancelNotificationThreadEvent) return 4;
    vigem_target_x360_unregister_notification(target);
    vigem_target_free(target);
  }
  std::cout << "ViGEm notification cancellation and join passed (no driver or gamepad created)\n";
}
