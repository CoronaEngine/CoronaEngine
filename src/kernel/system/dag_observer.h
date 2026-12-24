#pragma once

#include <cstdint>
#include <string_view>

namespace Corona::Kernel {

// Optional synchronous diagnostics. Unlike lifecycle hooks these run on the
// actual scheduler thread. Manual run_once() does not confer thread ownership.
enum class DagActivity { ThreadStart, Node, TickEnd, ThreadStop };
using DagObserver = void (*)(DagActivity, std::string_view node, std::uint64_t tick_ns) noexcept;

} // namespace Corona::Kernel
