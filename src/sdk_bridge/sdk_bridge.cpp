#include "sdk_bridge.h"

#include "editor_bridge.h"
#include "engine_bridge.h"

namespace Corona::Host::Bridge {

void install() {
    EngineBridge::install();
    EditorBridge::install();
}

void uninstall() {
    EngineBridge::uninstall();
    EditorBridge::uninstall();
}

}  // namespace Corona::Host::Bridge
