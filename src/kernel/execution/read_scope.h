#pragma once

#include <memory>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace Corona::Kernel::State {

// Thread-local only for the duration of a synchronous projection. Sources own
// their pinned inputs and validate their versions without locking the caller.
class ReadScope {
    inline static thread_local ReadScope* current_ = nullptr;
    ReadScope* previous_ = current_;

    struct Source {
        virtual ~Source() = default;
        virtual bool valid() const = 0;
    };
    template<class T>
    struct Entry final : Source {
        T value;
        explicit Entry(T input) : value(std::move(input)) {}
        bool valid() const override { return value.valid(); }
    };
    std::unordered_map<const void*, std::unique_ptr<Source>> sources_;

   public:
    ReadScope() { current_ = this; }
    // Lock in the caller's canonical order and release only after every pin.
    template<class... Channels>
    explicit ReadScope(const Channels&... channels) : ReadScope() {
        auto locks = std::tuple{channels.pin(*this)...};
    }

    ~ReadScope() { current_ = previous_; }
    ReadScope(const ReadScope&) = delete;
    ReadScope& operator=(const ReadScope&) = delete;

    static ReadScope* current() { return current_; }

    template<class T>
    static const T* find(const void* key) {
        if (!current_) return nullptr;
        const auto it = current_->sources_.find(key);
        if (it == current_->sources_.end()) return nullptr;
        return &dynamic_cast<const Entry<T>&>(*it->second).value;
    }

    template<class Factory>
    const auto& pin(const void* key, Factory capture) {
        using Item = Entry<decltype(capture())>;
        auto it = sources_.find(key);
        if (it == sources_.end()) {
            it = sources_.emplace(key, std::make_unique<Item>(capture())).first;
        }
        return dynamic_cast<const Item&>(*it->second).value;
    }

    [[nodiscard]] bool valid() const {
        for (const auto& [_, source] : sources_) {
            if (!source->valid()) return false;
        }
        return true;
    }
};

}  // namespace Corona::Kernel::State
