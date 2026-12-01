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
    [[nodiscard]] static RuntimeContext* current() noexcept;

    /// The instance owned by the active context, or nullptr when none owns that service.
    template <class T>
    [[nodiscard]] static T* find() noexcept {
        RuntimeContext* context = current();
        if (context == nullptr) return nullptr;
        const auto found = context->owned_.find(std::type_index(typeid(T)));
        if (found == context->owned_.end()) return nullptr;
        return static_cast<T*>(found->second.get());
    }

    /// Construct and own one service instance. Called during assembly only; the map is read-only
    /// afterwards, which is what makes find() safe from any thread.
    template <class T, class... Args>
    T& add(Args&&... args) {
        void* raw = new T(std::forward<Args>(args)...);
        owned_[std::type_index(typeid(T))] = std::unique_ptr<void, void (*)(void*)>(
            raw, [](void* pointer) { delete static_cast<T*>(pointer); });
        return *static_cast<T*>(raw);
    }


   private:
    std::unordered_map<std::type_index, std::shared_ptr<void>> owned_;
    RuntimeContext* previous_{nullptr};
};

}  // namespace Corona