#pragma once

// Host-layer UI pump entry. UI is a host/editor capability; the SDK Engine does not expose
// per-frame UI pumping.

namespace Corona::Sdk {

class Engine;

/// Pump the host UI frame once. This is host-only and is not part of the public C++ SDK or
/// the C ABI contract. It uses the runtime's UI thread affinity and the SDK's shutdown guard.
bool pump_host_ui(Engine& engine);

}  // namespace Corona::Sdk
