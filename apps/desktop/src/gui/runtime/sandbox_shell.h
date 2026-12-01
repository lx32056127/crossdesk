#pragma once

#include <functional>
#include <nlohmann/json.hpp>

namespace crossdesk::sandbox_shell {
bool Available();
std::function<bool()> Start(const nlohmann::json& arguments,
    std::function<bool()> active, std::function<void(bool, nlohmann::json)> reply);
}
