#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>
#include <nlohmann/json.hpp>

namespace crossdesk {
inline constexpr int kMaxSubscribedDisplays = 8;
inline constexpr int kMaxDisplaySlots = 32;
struct DisplaySubscription {
  uint32_t request_id = 0;
  std::vector<int> displays;
  nlohmann::json ToJson() const {
    return {{"type", "display_subscription"}, {"version", 1},
            {"request_id", request_id}, {"displays", displays}};
  }
  static std::optional<DisplaySubscription> Parse(const nlohmann::json& value) {
    try {
      if (value.at("type") != "display_subscription" || value.at("version") != 1 ||
          !value.at("version").is_number_integer() || !value.at("request_id").is_number_integer()) return {};
      const auto id = value.at("request_id").get<int64_t>();
      const auto& list = value.at("displays");
      if (id <= 0 || id > UINT32_MAX || !list.is_array() || list.empty() || list.size() > kMaxSubscribedDisplays) return {};
      DisplaySubscription request; request.request_id = uint32_t(id);
      for (const auto& item : list) {
        if (!item.is_number_integer()) return {};
        const auto index = item.get<int64_t>();
        if (index < 0 || index >= kMaxDisplaySlots ||
            std::find(request.displays.begin(), request.displays.end(), index) != request.displays.end()) return {};
        request.displays.push_back(int(index));
      }
      std::sort(request.displays.begin(), request.displays.end());
      return request;
    } catch (...) { return {}; }
  }
};
}  // namespace crossdesk
