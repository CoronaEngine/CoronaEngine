#pragma once

// Owns the runtime's service instances so they can be created and destroyed deterministically
// instead of living in function-local statics until process exit.
//
// Transitional contract: a service asks RuntimeContext::find<T>() for its instance and falls back
// to the process-wide static when no context is active. That keeps every existing call site
// working while the assembly points migrate; once all services are owned, the fallback goes away.

#include <atomic>
#include <memory>
#include <typeindex>
#include <unordered_map>
#include <vector>
#include <utility>

namespace Corona {

class RuntimeContext {
   public:
    RuntimeContext();
    ~RuntimeContext();

    RuntimeContext(const RuntimeContext&) = delete;
    RuntimeContext& operator=(const RuntimeContext&) = delete;
    RuntimeContext(RuntimeContext&&) = delete;
    RuntimeContext& operator=(RuntimeContext&&) = delete;

    /// The context that services should resolve against, or nullptr when none is active.
    [[nodiscard]] static RuntimeContext* current() noexcept {
        return slot().load(std::memory_order_acquire);
    }

    /// The instance owned by the active context, or nullptr when none owns that service.
    template <class T>
    [[nodiscard]] static T* find() noexcept {
        RuntimeContext* context = current();
        if (context == nullptr) return nullptr;
        const auto found = context->index_.find(std::type_index(typeid(T)));
        if (found == context->index_.end()) return nullptr;
        return static_cast<T*>(context->owned_[found->second].get());
    }

    /// Construct and own one service instance. Called during assembly only; the map is read-only
    /// afterwards, which is what makes find() safe from any thread.
    template <class T, class... Args>
    T& add(Args&&... args) {
        T* raw = new T(std::forward<Args>(args)...);
        index_[std::type_index(typeid(T))] = owned_.size();
        owned_.push_back(std::shared_ptr<void>(
            raw, [](void* pointer) { delete static_cast<T*>(pointer); }));
        return *raw;
    }


   private:
    /// Header-only so a target that only uses services (a test linking the resource manager,
    /// for example) does not need to link the kernel just for the pointer.
    static std::atomic<RuntimeContext*>& slot() noexcept {
        static std::atomic<RuntimeContext*> current{nullptr};
        return current;
    }

    /// Insertion order matters: services are destroyed in reverse, so a resource owner can
    /// be released before the GPU services it depends on.
    std::vector<std::shared_ptr<void>> owned_;
    std::unordered_map<std::type_index, std::size_t> index_;
    RuntimeContext* previous_{nullptr};
};

}  // namespace Corona