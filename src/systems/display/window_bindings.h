#pragma once

#include <systems/common/image/presentation_events.h>

#include <array>
#include <optional>
#include <map>
#include <utility>

namespace Corona::Systems::Detail {

// DAG-owned join of two independently ordered event streams. Registration
// and retirement for a window are ordered. A layer can precede either one.
// Keep only the latest revision per slot, including an early unbind.
class WindowBindings {
    using Command = LayerBindingChanged;
    struct Slot {
        std::uint64_t revision{};
        std::optional<Command> pending;
    };
    struct Entry {
        void* native{};
        std::array<Slot, layer_count> slots{};
    };

   public:
    [[nodiscard]] void* native(WindowKey window) const {
        const auto it = windows_.find(window);
        return it == windows_.end() ? nullptr : it->second.native;
    }

    [[nodiscard]] bool accepts(WindowKey window) const {
        if (!window) return false;
        // Rejected future registrations must not interrupt a live generation.
        if (native(window)) return true;
        const auto it = retired_.find(window.id);
        return it == retired_.end() || window.generation > it->second;
    }

    [[nodiscard]] bool can_register(WindowKey window, void* surface) const {
        if (!surface || !accepts(window)) return false;
        for (const auto& [key, entry] : windows_) {
            if (!entry.native) continue;
            if (window == key) return entry.native == surface;
            if (window.id == key.id || entry.native == surface) return false;
        }
        return true;
    }

    void failed(void* surface) {
        for (const auto& [key, entry] : windows_) {
            if (entry.native == surface) {
                retire(key);
                return;
            }
        }
    }

    template<class Apply>
    void registered(WindowKey window, void* surface, Apply&& apply) {
        auto& entry = windows_[window];
        entry.native = surface;
        for (auto& slot : entry.slots) {
            if (auto pending = std::exchange(slot.pending, {})) apply(surface, std::move(*pending));
        }
    }

    template<class Apply>
    void update(Command command, Apply&& apply) {
        const auto index = static_cast<unsigned>(command.layer);
        if (!accepts(command.window) || index >= layer_count) {
            cancel(command);
            return;
        }
        auto& entry = windows_[command.window];
        auto& slot = entry.slots[index];
        if (command.revision <= slot.revision) {
            cancel(command);
            return;
        }
        slot.revision = command.revision;
        if (entry.native) {
            apply(entry.native, std::move(command));
        } else {
            if (slot.pending) cancel(*slot.pending);
            slot.pending = std::move(command);
        }
    }

    void retire(WindowKey window) {
        if (!accepts(window) && !native(window)) return;
        // A future generation may be cancelled before an older surface's
        // removal was processed. Keep active routes until their own removal.
        auto& last = retired_[window.id];
        if (window.generation > last) last = window.generation;
        auto it = windows_.lower_bound({window.id, 0});
        while (it != windows_.end() && it->first.id == window.id &&
               it->first.generation <= window.generation) {
            if (it->second.native && it->first != window) {
                ++it;
                continue;
            }
            cancel_pending(it->second);
            it = windows_.erase(it);
        }
    }

    void clear() {
        for (auto& [window, entry] : windows_) cancel_pending(entry);
        windows_.clear();
        retired_.clear();
    }

   private:
    static void cancel(const Command& command) {
        if (command.first_present_ticket)
            command.first_present_ticket->cancel("Stale or cancelled window binding");
    }
    static void cancel_pending(Entry& entry) {
        for (const auto& slot : entry.slots)
            if (slot.pending) cancel(*slot.pending);
    }
    std::map<WindowKey, Entry> windows_;
    std::map<std::uint32_t, std::uint64_t> retired_;
};

}  // namespace Corona::Systems::Detail
