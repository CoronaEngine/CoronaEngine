#include <host/script/plugin_paths.h>

#include <algorithm>
#include <string>

namespace Corona::Script::Python::Paths {

std::filesystem::path from_utf8(std::string_view text) {
    // The engine passes UTF-8 paths across the host ABI. MSVC's u8path uses
    // MultiByteToWideChar(CP_UTF8) rather than the process ANSI code page.
    return std::filesystem::u8path(std::string{text});
}

std::string to_utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
#if defined(__cpp_char8_t)
    return std::string{reinterpret_cast<const char*>(text.data()), text.size()};
#else
    return std::string{text.data(), text.size()};
#endif
}

std::string normalize(const std::filesystem::path& path) {
    auto value = to_utf8(path);
    std::replace(value.begin(), value.end(), '\\', '/');
    return value;
}

}  // namespace Corona::Script::Python::Paths
