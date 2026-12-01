#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <nlohmann/json.hpp>

namespace crossdesk {
class DeviceTotp {
 public:
  using Document = nlohmann::json;
  using Update = std::function<void(const std::function<void(Document&)>&)>;
  explicit DeviceTotp(Update update) : update_(std::move(update)) {}
  static std::string NewSecret();
  bool Enabled() const;
  std::optional<int> Duration() const;
  bool ChangeDuration(const std::string& code, int seconds, int64_t now);
  void Enable(const std::string& secret, const std::string& code, int seconds, int64_t now);
  bool Disable(const std::string& code, int64_t now);
  void Revoke();
  bool Leased(const std::string& public_key, int64_t now) const;
  bool Approve(const std::string& public_key, const std::string& code, int64_t now);
 private:
  Update update_;
};
}
