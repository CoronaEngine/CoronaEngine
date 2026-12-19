#pragma once

// Host-provided editor-signal transport used by the embedded Python host bindings.
//
// The mailbox itself belongs to the editor host (`editor_host/editor_signal.h`). This header is
// the narrow service boundary: the host registers callbacks at startup, and the engine Python
// bindings can drain/settle through them without including or owning editor state.

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace Corona::Host {

struct PendingSignal {
    std::uint64_t id = 0;
    std::string name;
    std::string payload;
};

struct SignalCallbacks {
    std::optional<PendingSignal> (*take)() = nullptr;
    void (*settle)(std::uint64_t id, bool ok, const std::string& json) = nullptr;
};

namespace Detail {

inline std::mutex& signal_mutex() {
    static std::mutex mutex;
    return mutex;
}

inline SignalCallbacks& signal_callbacks() {
    static SignalCallbacks callbacks;
    return callbacks;
}

}  // namespace Detail

inline void set_signal_callbacks(SignalCallbacks callbacks) {
    std::lock_guard<std::mutex> lock(Detail::signal_mutex());
    Detail::signal_callbacks() = callbacks;
}

inline std::optional<PendingSignal> take_signal() {
    SignalCallbacks callbacks;
    {
        std::lock_guard<std::mutex> lock(Detail::signal_mutex());
        callbacks = Detail::signal_callbacks();
    }
    if (callbacks.take == nullptr) return std::nullopt;
    return callbacks.take();
}

inline void settle_signal(std::uint64_t id, bool ok, const std::string& json) {
    SignalCallbacks callbacks;
    {
        std::lock_guard<std::mutex> lock(Detail::signal_mutex());
        callbacks = Detail::signal_callbacks();
    }
    if (callbacks.settle != nullptr) callbacks.settle(id, ok, json);
}

}  // namespace Corona::Host
