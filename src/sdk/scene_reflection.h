#pragma once

namespace Corona::Reflection {
class Registry;
}

namespace Corona::Sdk::Bridge {

/// Register the scene dynamic functions (scene.*, actor.*, camera.*, model.*,
/// engine.*, texture.import). Returns false on registration conflicts.
bool register_scene_bridge();
bool register_scene_bridge(Reflection::Registry& registry);

/// Remove every function registered by register_scene_bridge().
void unregister_scene_bridge();

}  // namespace Corona::Sdk::Bridge
