#pragma once

// Private engine state. Included by the SDK implementation and the host-only UI pump;
// never installed and never exposed through the C ABI.

#include <CoronaEngine.h>

#include <engine.h>
#include <scene_runtime.h>
#include "scene_state.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace Corona::Sdk {

struct Engine::Impl {
#ifdef CORONA_SDK_SCENE_RUNTIME
    // SHARED SDK：场景专用装配，避免把 UI / Script / CEF / Python 拖进 DLL。
    std::unique_ptr<Corona::SceneRuntime> owned;
    Corona::SceneRuntime* runtime = nullptr;
#else
    std::unique_ptr<Corona::EngineRuntime> owned;
    Corona::EngineRuntime* runtime = nullptr;
#endif
    std::uint32_t systems = 0;
    bool started_once = false;  ///< a runtime has been assembled and then torn down
    /// Guards `scenes`; a Scene's own state is guarded by Scene::Impl::mutex.
    mutable std::mutex scenes_mutex;
    std::vector<std::shared_ptr<Scene::Impl>> scenes;
    /// Serializes the host entries that drive the runtime (`tick` / `flush` / `initialize` /
    /// `shutdown`). It is not held by the SDK's Scene/Actor/Camera calls, so a scene write never
    /// waits behind a frame.
    mutable std::mutex host_mutex;
    /// Serializes the host UI pump; shutdown takes it too, so a frame cannot be pumped into a
    /// runtime that is being torn down. Never held by `tick()`, which is what lets a host pump
    /// on one thread and step on another.
    mutable std::mutex ui_mutex;
};

}  // namespace Corona::Sdk
