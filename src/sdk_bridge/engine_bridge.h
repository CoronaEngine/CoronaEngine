#pragma once

// Engine-side host bridge: scene/actor/camera/model/engine methods that the editor exposes
// through `window.coronaNative`. This target owns the engine-facing bridge and will migrate to
// the C ABI; it never owns editor services or the editor signal mailbox.

namespace Corona::Host::EngineBridge {

void install();
void uninstall();

}  // namespace Corona::Host::EngineBridge
