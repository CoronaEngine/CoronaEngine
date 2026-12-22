#pragma once

namespace Corona::Sdk::Bridge {

/// Register the scene dynamic functions (scene.*, actor.*, camera.*, model.*,
/// engine.*, texture.import). Repeated calls are idempotent.
bool register_scene_bridge();

/// Remove every function registered by register_scene_bridge().
void unregister_scene_bridge();

}  // namespace Corona::Sdk::Bridge
