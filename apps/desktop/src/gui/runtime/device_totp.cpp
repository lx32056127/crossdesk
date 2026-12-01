#include "runtime/device_totp.h"
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace crossdesk {
namespace {
constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
bool HasPolicy(const nlohmann::json& document) {
  if (!document.is_object()) throw std::runtime_error("Invalid local TOTP document");
  const auto policy = document.find("totp");
  if (policy == document.end()) return false;
  const auto& secret = policy->at("secret").get_ref<const std::string&>();
  const auto& seconds = policy->at("seconds");
  if (secret.size() != 32 || secret.find_first_not_of(alphabet) != secret.npos ||
      !seconds.is_number_integer() || seconds < 0 || seconds > 365 * 86400 ||
      !policy->at("last_step").is_number_integer() || !policy->at("leases").is_object())
    throw std::runtime_error("Invalid local TOTP configuration");
  return true;
}

int64_t Match(const std::string& secret, const std::string& code, int64_t now) {
  if (secret.size() != 32 || code.size() != 6 || now < 30) return -1;
  std::array<unsigned char,20> key{};
  unsigned bits = 0, buffer = 0, index = 0;
  for (char c : secret) {
    const auto digit = alphabet.find(c);
    if (digit == alphabet.npos) throw std::runtime_error("Invalid local TOTP key");
    buffer = (buffer << 5) | static_cast<unsigned>(digit);
    bits += 5;
    if (bits >= 8) { bits -= 8; key[index++] = (buffer >> bits) & 255; }
  }
  int64_t matched = -1;
  for (int64_t step = now / 30 - 1; step <= now / 30 + 1; ++step) {
    std::array<unsigned char,8> counter{};
    uint64_t n = static_cast<uint64_t>(step);
    for (size_t i = counter.size(); i > 0; --i) { counter[i-1] = n & 255; n >>= 8; }
    std::array<unsigned char,EVP_MAX_MD_SIZE> digest{};
    unsigned length = 0;
    if (!HMAC(EVP_sha1(), key.data(), key.size(), counter.data(), counter.size(),
              digest.data(), &length) || length != 20) throw std::runtime_error("TOTP unavailable");
    unsigned offset = digest[19] & 15;
    uint32_t number = digest[offset] & 127;
    for (unsigned i = 1; i <= 3; ++i) number = (number << 8) | digest[offset+i];
    char digits[7]{};
    std::snprintf(digits, sizeof(digits), "%06u", number % 1000000u);
    if (CRYPTO_memcmp(code.data(), digits, 6) == 0) matched = step;
    OPENSSL_cleanse(digest.data(), digest.size());
  }
  OPENSSL_cleanse(key.data(), key.size());
  return matched;
}

bool Verify(nlohmann::json& policy, const std::string& code, int64_t now) {
  if (policy.value("retry_at", int64_t{0}) > now) return false;
  auto step = Match(policy.at("secret").get_ref<const std::string&>(), code, now);
  if (step < 0 || step <= policy.value("last_step", int64_t{-1})) {
    int failures = policy.value("failures", 0) + 1;
    if (failures >= 5) { policy["retry_at"] = now + 60; failures = 0; }
    policy["failures"] = failures;
    return false;
  }
  policy["last_step"] = step;
  policy.erase("failures");
  policy.erase("retry_at");
  return true;
}
}
std::string DeviceTotp::NewSecret() {
  // 32 independent base32 symbols provide 160 bits of entropy.
  std::array<unsigned char,32> bytes{};
  if (RAND_priv_bytes(bytes.data(), bytes.size()) != 1) throw std::runtime_error("Random source unavailable");
  std::string secret;
  for (auto byte : bytes) secret += alphabet[byte & 31];
  OPENSSL_cleanse(bytes.data(), bytes.size());
  return secret;
}
bool DeviceTotp::Enabled() const {
  return Duration().has_value();
}
std::optional<int> DeviceTotp::Duration() const {
  std::optional<int> seconds;
  update_([&](Document& d) { if (HasPolicy(d)) seconds = d.at("totp").at("seconds").get<int>(); });
  return seconds;
}
bool DeviceTotp::ChangeDuration(const std::string& code, int seconds, int64_t now) {
  if (seconds < 0 || seconds > 365 * 86400) throw std::invalid_argument("授权时长无效");
  bool changed = false;
  update_([&](Document& d) {
    if (!HasPolicy(d)) return;
    auto& policy = d.at("totp");
    if (!Verify(policy, code, now)) return;
    if (policy.at("seconds") != seconds) {
      policy["seconds"] = seconds;
      policy["leases"] = Document::object();
    }
    changed = true;
  });
  return changed;
}
void DeviceTotp::Enable(const std::string& secret, const std::string& code, int seconds, int64_t now) {
  auto step = Match(secret, code, now);
  if (step < 0 || seconds < 0 || seconds > 365 * 86400)
    throw std::invalid_argument("验证码或授权时长无效");
  update_([&](Document& d) {
    if (d.contains("totp")) throw std::runtime_error("请先使用原验证码关闭 2FA");
    d["totp"] = {{"secret",secret},{"seconds",seconds},{"last_step",step},{"leases",Document::object()}};
  });
}
bool DeviceTotp::Disable(const std::string& code, int64_t now) {
  bool disabled = false;
  update_([&](Document& d) {
    if (d.contains("totp") && Verify(d.at("totp"), code, now)) {
      d.erase("totp"); disabled = true;
    }
  });
  return disabled;
}
void DeviceTotp::Revoke() {
  update_([](Document& d) { if (d.contains("totp")) d.at("totp")["leases"] = Document::object(); });
}
bool DeviceTotp::Leased(const std::string& key, int64_t now) const {
  bool valid = false;
  update_([&](Document& d) {
    if (!HasPolicy(d) || d.at("totp").at("seconds") == 0) return;
    const auto& leases = d.at("totp").at("leases");
    const auto lease = leases.find(key);
    if (lease == leases.end()) return;
    if (!lease->is_number_integer()) throw std::runtime_error("Invalid local TOTP lease");
    valid = *lease > now;
  });
  return valid;
}
bool DeviceTotp::Approve(const std::string& key, const std::string& code, int64_t now) {
  bool valid = false;
  update_([&](Document& d) {
    if (!HasPolicy(d) || key.size() != 64) return;
    auto& policy = d.at("totp");
    if (!Verify(policy, code, now)) return;
    int seconds = policy.at("seconds");
    auto& leases = policy.at("leases");
    for (auto it = leases.begin(); it != leases.end();) {
      if (it.value().get<int64_t>() <= now) it = leases.erase(it); else ++it;
    }
    if (seconds > 0) {
      if (leases.size() >= 128 && !leases.contains(key)) throw std::runtime_error("请先撤销旧授权");
      leases[key] = now + seconds;
    }
    valid = true;
  });
  return valid;
}
}
