#pragma once
#include "runtime/device_identity_store.h"
#include "platform/path_backend.h"
#include "network/lan/lan_identity.h"
#if defined(_WIN32) && !CROSSDESK_PORTABLE
#include "platform/windows/service/shared_identity.h"
#endif

namespace crossdesk::access_password {
using Json = nlohmann::json;

inline void Update(const std::function<void(Json&)>& change) {
#if defined(_WIN32) && !CROSSDESK_PORTABLE
  SharedHostIdentity::UpdateAccessPassword(change);
#else
  device_identity_store::Update(platform::GetConfigPath("CrossDesk") / "access-password",
      [&](Json& document, bool) { change(document); });
#endif
}

inline Json Read() {
  Json policy;
  Update([&](Json& document) {
    if (!document.value("enabled", true)) return;
    policy = {{"version", 1}};
    if (document.contains("fixed")) {
      const auto& verifier = document.at("fixed");
      if (!lan::Identity::CurrentVerifier(verifier))
        throw std::runtime_error("无法读取固定密码");
      policy["fixed"] = verifier;
    }
  });
  return policy;
}

inline void Set(const std::string& mode, const std::string& password) {
  Json verifier;
  if (mode == "fixed") verifier = lan::Identity::RegisterPassword(password);
  Update([&](Json& document) {
    document["enabled"] = mode != "disabled";
    if (mode == "fixed") document["fixed"] = verifier;
    else document.erase("fixed");
  });
}
}
