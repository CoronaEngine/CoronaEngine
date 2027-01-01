#include <core/engine_extensions.h>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace Corona {

namespace {

struct ProviderRegistry {
    std::mutex mutex;
    bool open{true};
    std::vector<EngineSystemProvider> extensions;
    std::unordered_map<std::uint32_t, EngineSystemProvider> providers;
};

ProviderRegistry& registry() {
    static ProviderRegistry instance;
    return instance;
}

bool is_optional_system_bit(std::uint32_t bit) {
    return bit == kEngineSystemUi || bit == kEngineSystemPresentation || bit == kEngineSystemScript;
}

}  // namespace

bool register_engine_system_provider(EngineSystemProvider provider) {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    if (!state.open || !provider.create || provider.name.empty()) return false;
    if (std::ranges::any_of(state.providers, [&](const auto& entry) {
            return entry.second.name == provider.name;
        }) || std::ranges::any_of(state.extensions, [&](const auto& item) {
            return item.name == provider.name;
        })) return false;
    if (provider.bit == kEngineSystemExtension) {
        state.extensions.push_back(std::move(provider));
        return true;
    }
    if (!is_optional_system_bit(provider.bit)) return false;
    return state.providers.emplace(provider.bit, std::move(provider)).second;
}

std::vector<EngineSystemProvider> engine_extension_providers() {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    return state.extensions;
}

bool unregister_engine_system_provider(std::uint32_t bit, std::string_view name) {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    if (bit == kEngineSystemExtension) {
        return std::erase_if(state.extensions, [&](const auto& p) { return p.name == name; }) != 0;
    }
    return state.providers.erase(bit) != 0;
}

void clear_engine_system_providers() {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    state.providers.clear();
    state.extensions.clear();
}

void set_engine_system_registration_open(bool open) {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    state.open = open;
}

bool has_engine_system_provider(std::uint32_t bit) {
    auto& state = registry();
    std::lock_guard lock(state.mutex);
    if (bit == kEngineSystemExtension) return !state.extensions.empty();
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
