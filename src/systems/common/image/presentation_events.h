#pragma once

#include "image_source.h"
#include <concurrency/dispatch.h>
#include <limits>
#include <systems/common/window/window_ticket.h>
#include <systems/common/window/window_key.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace Corona {

// Slots identify independent bindings, not a particular image format or producer.
enum class LayerId : std::uint8_t { First, Second };
inline constexpr unsigned layer_count = 2;

struct PresentationOpened {
    WindowKey window;
    void* surface{};
    std::optional<WindowTicket> registration_ticket;
};

struct PresentationClosed {
    WindowKey window;
    WindowTicket removal_ticket;
};

enum class ImagePlacement : std::uint8_t { Fill, FrameViewport };

struct LayerBindingChanged {
    WindowKey window;
    LayerId layer{};
    std::uint64_t revision{1};
    ImageSource source; // An empty handle unbinds this revision.
    int order{};
    ImagePlacement placement{ImagePlacement::Fill};
    // A paced layer can coalesce faster peers for a bounded interval.
    int target_fps{};
    std::chrono::milliseconds coalesce_budget{};
    bool requires_successful_step{};
    std::optional<WindowTicket> first_present_ticket;
};

using PresentationEvent = std::variant<PresentationOpened, PresentationClosed, LayerBindingChanged>;

// A single subscriber transfers reliable control events to the DAG owner.
// Source handles are weak. No reader, pixel buffer or GPU lock is enqueued.
class PresentationEvents {
   public:
    static PresentationEvents& instance() {
        static PresentationEvents channel;
        return channel;
    }

    void open() {
        std::lock_guard lock(mutex_);
        closed_ = false;
    }
    [[nodiscard]] bool submit(PresentationEvent event) {
        std::lock_guard lock(mutex_);
        if (!closed_) {
            return Dispatch::post(events_, std::move(event));
        }
        settle(event);
        return std::holds_alternative<PresentationClosed>(event);
    }
    // Called only after all GPU work and native presentation resources retire.
    // Race-free with concurrent removal, including after the final drain.
    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        for (const auto& event : events_.drain()) settle(event);
    }
    [[nodiscard]] auto drain() {
        return events_.drain();
    }

   private:
    static void settle(const PresentationEvent& event) {
        if (const auto* open = std::get_if<PresentationOpened>(&event)) {
            if (open->registration_ticket) open->registration_ticket->cancel("Display closed");
        } else if (const auto* binding = std::get_if<LayerBindingChanged>(&event)) {
            if (binding->first_present_ticket) binding->first_present_ticket->cancel("Display closed");
        } else {
            std::get<PresentationClosed>(event).removal_ticket.succeed();
        }
    }
    std::mutex mutex_;
    bool closed_ = true;
    // Reliable control events may not be evicted when the renderer falls behind.
    Dispatch::Queue<PresentationEvent> events_{(std::numeric_limits<std::size_t>::max)()};
};

}  // namespace Corona
