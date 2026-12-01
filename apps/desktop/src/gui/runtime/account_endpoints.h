#pragma once
#include "runtime/device_identity_store.h"
#include "platform/path_backend.h"
#include <stdexcept>
#include <string>

namespace crossdesk {
inline auto AccountStore() { return platform::GetConfigPath("CrossDesk") / "account-endpoints"; }

inline std::string AccountKey(const std::string& host, int port) {
  return nlohmann::json::array({host, port}).dump();
}
struct AccountController { std::string id; bool owns_target = false; };
inline AccountController LocalAccountController(const std::string& host, int port, const std::string& target) {
  const auto doc = device_identity_store::Read(AccountStore());
  const auto key = AccountKey(host, port);
  if (!doc || !doc->contains(key)) return {};
  const auto& binding = doc->at(key);
  for (const auto& id : binding.at("devices"))
    if (id == target) return {binding.at("self").get<std::string>(), true};
  if (binding.value("account_only", false) || binding.value("password_join", false)) {
    if (binding.at("devices").empty())
      throw std::runtime_error("Sign in to your CrossDesk account on this device first");
    return {binding.at("self").get<std::string>(), false};
  }
  return {};
}
inline void SaveAccountEndpoint(const std::string& host, int port, const std::string& self,
                                const nlohmann::json& devices, bool account_only, bool password_join) {
  if (self.size() != 9 || self.find_first_not_of("0123456789") != std::string::npos) return;
  device_identity_store::Update(AccountStore(), [&](auto& doc, bool) {
    const auto key = AccountKey(host, port);
    nlohmann::json ids = nlohmann::json::array();
    for (const auto& device : devices) ids.push_back(device.at("id"));
    if (ids.empty() && !account_only && !password_join) doc.erase(key);
    else doc[key] = {{"self",self},{"devices",std::move(ids)},{"account_only",account_only},{"password_join",password_join}};
  });
}
}
