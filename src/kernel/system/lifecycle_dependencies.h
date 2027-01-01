#pragma once
#include <span>
#include <string>

namespace Corona::Kernel {

// Optional ordering constraints between registered systems. An absent system
// (e.g. a window provider in a headless session) contributes no edge.
// This interface does not affect frame scheduling or the public plugin ABI.
class LifecycleDependencies {
   public:
    virtual ~LifecycleDependencies() = default;
    virtual std::span<const std::string> initialize_after() const = 0;
};

}  // namespace Corona::Kernel
