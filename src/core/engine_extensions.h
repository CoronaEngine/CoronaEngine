#pragma once

#include <core/engine.h>
#include <kernel/system/i_system.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Corona {

using OptionalSystemFactory = std::function<std::shared_ptr<Kernel::ISystem>()>;

struct EngineSystemProvider {
    std::uint32_t bit{0};
    std::string name;
    OptionalSystemFactory create;
    PresentationPump pump{};
};

/// Register the host module that provides an optional system bit (UI, presentation, Script or named extension).
/// Registration is process-wide, happens before engine.initialize(), and rejects
/// duplicates so the first provider stays in effect.
bool register_engine_system_provider(EngineSystemProvider provider);
bool unregister_engine_system_provider(std::uint32_t bit, std::string_view name = {});
/// Snapshot in registration order. Invoke factories outside the registry lock.
std::vector<EngineSystemProvider> engine_extension_providers();
void clear_engine_system_providers();
/// Providers are selected while the engine initializes. Close registration once
/// initialization consumes them; shutdown reopens it for tests/recovery.
void set_engine_system_registration_open(bool open);
[[nodiscard]] bool has_engine_system_provider(std::uint32_t bit);
[[nodiscard]] std::shared_ptr<Kernel::ISystem> create_engine_system(std::uint32_t bit,
                                                                    PresentationPump* pump_out);

}  // namespace Corona
