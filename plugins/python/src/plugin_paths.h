#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace Corona::Script::Python::Paths {

/// Convert UTF-8 text (the plugin ABI spelling) to a native filesystem path.
std::filesystem::path from_utf8(std::string_view text);
std::string to_utf8(const std::filesystem::path& path);

/// UTF-8 path with forward slashes, matching the old PathCfg spelling.
std::string normalize(const std::filesystem::path& path);

}  // namespace Corona::Script::Python::Paths
