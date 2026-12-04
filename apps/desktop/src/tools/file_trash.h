#pragma once
#include <filesystem>

namespace crossdesk {
// Never falls back to permanent deletion. False leaves error handling to UI.
bool MoveFileToTrash(const std::filesystem::path& path);
}
