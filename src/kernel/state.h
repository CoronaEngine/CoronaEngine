#pragma once

#include <kernel/execution/state_channel.h>

namespace Corona::Kernel::State {

// Pass distinct sources in the same order on all threads. The scope owns
// immutable inputs, never the channel locks, during application reads.
template<class... Channels>
[[nodiscard]] ReadScope read_scope(const Channels&... channels) {
    return ReadScope(channels...);
}

}  // namespace Corona::Kernel::State
