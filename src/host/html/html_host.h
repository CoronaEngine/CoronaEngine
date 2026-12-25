#pragma once

#include <optional>

namespace Corona::Html {

/// Call before launching any application threads. Returns a failure code if
/// child processes cannot be prohibited, helper arguments were supplied or
/// the browser framework failed to load.
[[nodiscard]] std::optional<int> initialize_for_process(int argc, char* argv[]);

}  // namespace Corona::Html
