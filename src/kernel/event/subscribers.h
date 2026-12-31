#pragma once

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace Corona::Kernel {

// The token owns the slot. Snapshot weak references in registration order so
// one callback can cancel a later callback or subscribe for the next delivery.
// Never invoke a listener or destroy its captures under the registry lock.
template <typename Slot>
class EventSubscribers {
   public:
    template <typename... Args>
    [[nodiscard]] std::shared_ptr<Slot> subscribe(Args&&... args) {
        auto slot = std::make_shared<Slot>(std::forward<Args>(args)...);
        std::lock_guard lock(mutex_);
        if (slots_.size() == slots_.capacity()) prune();
        slots_.emplace_back(slot);
        return slot;
    }

    // Publishers may run concurrently. Each queue owns its synchronization.
    template <typename Visit>
    void visit(Visit&& visit) const {
        std::vector<std::weak_ptr<Slot>> snapshot;
        {
            std::lock_guard lock(mutex_);
            prune();
            snapshot = slots_;
        }
        for (const auto& entry : snapshot) {
            if (auto slot = entry.lock()) visit(*slot);
        }
    }

    // Cursor-based consumers require one dispatcher. Reentrant or concurrent
    // pumps leave new work for the next call on the host thread.
    template <typename Visit>
    void dispatch(Visit&& listener) {
        if (dispatching_.test_and_set(std::memory_order_acquire)) return;
        struct Reset {
            std::atomic_flag& flag;
            ~Reset() { flag.clear(std::memory_order_release); }
        } reset{dispatching_};
        visit(std::forward<Visit>(listener));
    }

    // Teardown must not allocate a snapshot or keep consumers waiting.
    template <typename Close>
    void close_all(Close&& close) {
        std::vector<std::weak_ptr<Slot>> detached;
        {
            std::lock_guard lock(mutex_);
            detached.swap(slots_);
        }
        for (const auto& entry : detached) {
            if (auto slot = entry.lock()) close(*slot);
        }
    }

   private:
    void prune() const {
        std::erase_if(slots_, [](const auto& slot) { return slot.expired(); });
    }

    mutable std::mutex mutex_;
    mutable std::vector<std::weak_ptr<Slot>> slots_;
    std::atomic_flag dispatching_{};
};

}  // namespace Corona::Kernel
