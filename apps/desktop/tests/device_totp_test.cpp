#include "runtime/device_totp.h"
#include <iostream>
#include <stdexcept>

static void Check(bool ok) {
  if (!ok) throw std::runtime_error("Device TOTP verification failed");
}

template <typename F>
static void CheckReadError(F read) {
  try { read(); } catch (const std::exception&) { return; }
  throw std::runtime_error("Invalid TOTP storage was accepted");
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
  saved["totp"]["leases"][a] = 2000000000;
  Check(!policy.Leased(a, 1234567890));  // A session-only policy ignores saved leases.
  saved["totp"]["seconds"] = 60;
  saved["totp"]["secret"] = "corrupt";
  CheckReadError([&] { policy.Enabled(); });
  CheckReadError([&] { policy.Leased(a, 1234567890); });
  saved["totp"]["secret"] = seed;
  saved["totp"]["leases"][a] = "corrupt";
  CheckReadError([&] { policy.Leased(a, 1234567890); });
  DeviceTotp unreadable([](const auto&) { throw std::runtime_error("read failed"); });
  CheckReadError([&] { unreadable.Enabled(); });
  CheckReadError([&] { unreadable.Leased(a, 1234567890); });
  DeviceTotp::Document changed = DeviceTotp::Document::object();
  DeviceTotp settings([&](const auto& edit) { edit(changed); });
  Check(!settings.Duration());
  settings.Enable(seed, "287082", 60, 59);
  Check(settings.Approve(a, "081804", 1111111109));
  Check(!settings.ChangeDuration("bad", 0, 1111111111) && settings.Duration() == 60);
  Check(settings.Leased(a, 1111111111));
  Check(settings.ChangeDuration("050471", 0, 1111111111) && settings.Duration() == 0);
  Check(changed.at("totp").at("leases").empty() && !settings.Leased(a, 1111111112));
  Check(DeviceTotp::NewSecret().size() == 32 && DeviceTotp::NewSecret() != DeviceTotp::NewSecret());
  std::cout << "RFC 6238, replay, lockout, session-only, key binding, expiry, revocation and storage errors passed\n";
}
