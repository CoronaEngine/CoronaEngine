#pragma once

#include <string_view>

namespace Corona::Kernel {

enum class DagSceneState { Complete, Paused, Failed };

// Optional final stage on the scheduler's own thread. It has a different
// lifetime from the host-side start/stop hooks and is outside scene gating.
class IDagTail {
public:
    virtual ~IDagTail() = default;
    [[nodiscard]] virtual std::string_view get_name() const = 0;
    virtual bool dag_enter() = 0;
    virtual void dag_step(DagSceneState scene) = 0;
    // Called once even on partial initialization, before the thread exits.
    virtual void dag_leave() = 0;
};

}  // namespace Corona::Kernel
