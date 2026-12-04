#include "runtime/tool_access_deadlines.h"
#include <iostream>
#include <stdexcept>
using namespace crossdesk;
using namespace std::chrono_literals;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
  try {
    ToolAccessDeadlines limits;
    const ToolAccessDeadlines::Link a{"a", "epoch-1", true}, b{"b", "epoch-2", true}, newer{"a", "epoch-3", true};
    const auto now = ToolAccessDeadlines::Clock::now();
    Check(!limits.Arm({"host", "epoch", false}, 15, now) && !limits.Arm(a, 0, now) && !limits.Arm(a, 1441, now), "invalid scope or duration accepted");
    Check(limits.Arm(a, 1, now) && limits.Arm(b, 2, now), "arming failed");
    Check(limits.Remaining(a, now) == 60 && limits.Remaining(a, now + 59999ms) == 1, "countdown rounding failed");
    Check(limits.CanGrant(a, now + 59999ms) && !limits.CanGrant(a, now + 60s), "deadline boundary incorrect");
    bool granted = true;
    const auto expired = limits.Expire({a, b}, now + 60s);
    for (const auto& link : expired) if (link == a) granted = false;
    Check(!granted && expired == std::vector{a} && limits.CanGrant(b, now + 60s), "expiry crossed connection boundary");
    Check(limits.Expire({a, b}, now + 61s).empty() && !limits.CanGrant(a, now + 61s), "expired grant reopened or repeatedly fired");
    limits.Clear(a);
    Check(limits.CanGrant(a, now + 61s) && !granted, "clearing a limit must not grant capabilities");
    limits.Block(a); Check(!limits.CanGrant(a, now) && limits.Remaining(a, now) == 0, "manual suspension failed");
    limits.Expire({newer, b}, now + 70s);
    Check(limits.CanGrant(newer, now + 70s) && !limits.Remaining(a, now), "old connection state leaked across reconnect");
    limits.Arm(newer, 1, now);
    Check(limits.Expire({}, now + 10s) == std::vector({b, newer}), "limited disconnected tools were not revoked");
    Check(limits.Expire({newer}, now + 10min).empty(), "disconnect retained a scheduled revocation");
    std::cout << "Tool permission deadlines, boundary ordering, suspension, reconnect and isolation passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
