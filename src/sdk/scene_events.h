#pragma once

#include <CoronaEngine.h>
#include <functional>

namespace Corona::Sdk {
// Hold the returned token for the lifetime of one subscription. Dropping the
// last copy stops future delivery. An already executing callback may finish.
// Events accepted after registration are delivered on tick/poll_host.
using SceneSubscription = std::shared_ptr<void>;
using SceneListener = std::function<void(const SceneChanges&)>;
[[nodiscard]] SceneSubscription subscribe_scene(Scene scene, SceneListener listener);
}  // namespace Corona::Sdk
