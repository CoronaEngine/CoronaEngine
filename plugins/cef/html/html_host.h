#pragma once

#include <optional>

namespace Corona::Html {

/// Plugin entry path. The application already installed its single-process
/// policy before loading any modules. Do not install it again from a DLL.
[[nodiscard]] std::optional<int> prepare_browser_for_host(int argc, char* argv[]);

}  // namespace Corona::Html
