#include <core/engine_extensions.h>

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace Corona {

namespace {

struct ProviderRegistry {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, EngineSystemProvider> providers;
};

ProviderRegistry& registry() {
    static ProviderRegistry instance;
    return instance;
}

bool is_optional_system_bit(std::uint32_t bit) {
    return bit == kEngineSystemUi || bit == kEngineSystemHtml || bit == kEngineSystemScript;
}

std::atomic<bool>& registration_open() {
    static std::atomic<bool> open{true};
    return open;
}

}  // namespace

bool register_engine_system_provider(EngineSystemProvider provider) {
    if (!registration_open().load(std::memory_order_acquire) ||
        !is_optional_system_bit(provider.bit) || !provider.create) {
        return false;
    }
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    return state.providers.emplace(provider.bit, std::move(provider)).second;
}

bool unregister_engine_system_provider(std::uint32_t bit) {
    if (!is_optional_system_bit(bit)) {
        return false;
    }
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    return state.providers.erase(bit) != 0;
}

void clear_engine_system_providers() {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    state.providers.clear();
}

void set_engine_system_registration_open(bool open) {
    registration_open().store(open, std::memory_order_release);
}

bool has_engine_system_provider(std::uint32_t bit) {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    return state.providers.find(bit) != state.providers.end();
}

std::shared_ptr<Kernel::ISystem> create_engine_system(std::uint32_t bit,
                                                      PresentationPump* pump_out) {
    OptionalSystemFactory factory;
    PresentationPump pump;
    {
        auto& state = registry();
        std::lock_guard lock(state.mutex);
        const auto found = state.providers.find(bit);
        if (found == state.providers.end()) {
            if (pump_out) {
                *pump_out = PresentationPump{};
            }
            return nullptr;
        }
        factory = found->second.create;
        pump = found->second.pump;
    }
    if (pump_out) {
        *pump_out = std::move(pump);
    }
    return factory ? factory() : nullptr;
}

}  // namespace Corona
