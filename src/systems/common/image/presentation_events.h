#pragma once

#include "image_source.h"
#include <systems/common/display_surface_lifecycle.h>
#include <systems/common/window/window_key.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace Corona {

struct PresentationOpened {
    WindowKey window;
    void* surface{};
    std::optional<Display::SurfaceCompletionTicket> registration_ticket;
};

struct PresentationClosed {
    WindowKey window;
    Display::SurfaceCompletionTicket removal_ticket;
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
    std::optional<Display::SurfaceCompletionTicket> first_present_ticket;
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
            events_.push_back(std::move(event));
            return true;
        }
        settle(event);
        return std::holds_alternative<PresentationClosed>(event);
    }
    // Called only after all GPU work and native presentation resources retire.
    // Race-free with concurrent removal, including after the final drain.
    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        for (const auto& event : events_) settle(event);
        events_.clear();
    }
    [[nodiscard]] auto drain() {
        std::lock_guard lock(mutex_);
        std::vector<PresentationEvent> batch;
        batch.swap(events_);
        return batch;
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
    std::vector<PresentationEvent> events_;
};

}  // namespace Corona
