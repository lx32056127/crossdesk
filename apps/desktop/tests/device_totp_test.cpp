#include "runtime/device_totp.h"
#include <iostream>
#include <stdexcept>

static void Check(bool ok) {
  if (!ok) throw std::runtime_error("Device TOTP verification failed");
}

int main() {
  using crossdesk::DeviceTotp;
  DeviceTotp::Document saved = DeviceTotp::Document::object();
  DeviceTotp::Update store = [&](const auto& change) { change(saved); };
  DeviceTotp policy(store);
  const std::string seed = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";  // RFC 6238 SHA-1 test key.
  const std::string a(64, 'a'), b(64, 'b');
  Check(!policy.Enabled());
  policy.Enable(seed, "287082", 60, 59);
  Check(policy.Enabled() && !policy.Approve(a, "287082", 59));
  Check(policy.Approve(a, "081804", 1111111109));
  DeviceTotp restarted(store);
  Check(restarted.Leased(a, 1111111168));
  Check(!restarted.Leased(a, 1111111169) && !restarted.Leased(b, 1111111109));
  Check(!restarted.Approve(b, "081804", 1111111109));
  restarted.Revoke();
  Check(!restarted.Leased(a, 1111111110));
  Check(restarted.Disable("050471", 1111111111) && !policy.Enabled());
  policy.Enable(seed, "287082", 0, 59);
  for (int i = 0; i < 5; ++i) Check(!policy.Approve(a, "abcdef", 1111111111));
  Check(!policy.Approve(a, "050471", 1111111111));
  Check(policy.Approve(a, "005924", 1234567890) && !policy.Leased(a, 1234567890));
  Check(DeviceTotp::NewSecret().size() == 32 && DeviceTotp::NewSecret() != DeviceTotp::NewSecret());
  std::cout << "RFC 6238, replay, lockout, session-only, key binding, expiry and revocation passed\n";
}
