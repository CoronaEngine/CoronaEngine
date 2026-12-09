#include <chrono>
#include <corona/ecs/structural_commands.h>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>

#include "corona/systems/display/published_image.h"

namespace {
using Corona::Systems::Detail::ImageFrameMetadata;
using Corona::Systems::Detail::PublishedImage;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void idle_eviction_rejects_cached_and_reused_handles() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage producer(handle);
    const auto cached = producer;
    const auto snapshot = cached;
    hub.image_write(handle)->metadata.frame_index = 42;
    for (int idle_frames = 1; idle_frames <= 240; ++idle_frames) {
        auto access = snapshot.acquire_write(hub);
        expect(access && access->images()->metadata.frame_index == 42, "last frame remains accessible before eviction");
    }
    producer.retire().wait();
    expect(!cached.acquire_write(hub), "cached layer must reject an evicted slot");
    expect(!snapshot.acquire_write(hub), "copied snapshot must reject an evicted slot");

    // Republish the same ECS handle under a new publication lifetime.
    hub.image_write(handle)->metadata.frame_index = 99;
    PublishedImage reactivated(handle);
    expect(!snapshot.acquire_write(hub), "old snapshot must not read another allocation");
    {
        auto access = reactivated.acquire_write(hub);
        expect(access && access->images()->metadata.frame_index == 99, "reactivated image should be accessible");
    }
    reactivated.retire().wait();
    Corona::Ecs::destroy_image_entity(handle);
}

void retirement_waits_for_image_access_and_receipt_writeback() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage producer(handle);
    auto access = producer.acquire_write(hub);
    auto retirement = producer.retire();
    expect(!producer.acquire_write(hub), "retirement must reject new acquisitions immediately");
    std::promise<void> waiting;
    auto entered = waiting.get_future();
    auto completed = std::async(std::launch::async, [&]() {
        retirement.wait([&]() { waiting.set_value(); });
        // Acquiring here also proves the storage lock died before the lease.
        expect(Corona::Ecs::try_get<Corona::ImageDevice>(handle)->consumed_receipt.serial == 7,
               "retirement must observe final consumed receipt");
    });
    entered.wait();
    expect(completed.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
           "retirement must wait while Display holds the image");
    access->images()->consumed_receipt.serial = 7;
    access.reset();
    completed.get();
    Corona::Ecs::destroy_image_entity(handle);
}

void layer_retirement_does_not_retire_the_surface_or_ui() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto optics_id = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage optics(optics_id);
    const auto ui_id = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage ui(ui_id);
    Corona::Systems::Detail::SurfaceFrameCoordinator surface;
    expect(surface.activate(1), "surface should activate");
    auto snapshot = surface.capture(1);
    optics.retire().wait();
    Corona::Ecs::destroy_image_entity(optics_id);
    auto frame = surface.begin_frame(snapshot, [&]() { return ui.acquire_write(hub); });
    expect(frame && frame->images(), "UI must remain accessible on an optics-idle surface");
    frame.reset();
    auto removed = surface.retire(1);
    bool attempted_image_access = false;
    auto stale_frame = surface.begin_frame(snapshot, [&]() {
        attempted_image_access = true;
        return ui.acquire_write(hub);
    });
    expect(!stale_frame && !attempted_image_access, "surface removal must still guard image access");
    removed.wait();
    ui.retire().wait();
    Corona::Ecs::destroy_image_entity(ui_id);
}

void partial_image_acquisition_releases_image_and_surface_leases() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto optics_id = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    const auto ui_id = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage optics(optics_id);
    PublishedImage ui(ui_id);
    Corona::Systems::Detail::SurfaceFrameCoordinator surface;
    expect(surface.activate(1), "surface should activate");
    ui.retire().wait();
    bool caught = false;
    try {
        (void)surface.begin_frame(surface.capture(1), [&] {
            auto first = optics.acquire_write(hub);
            expect(first && first->images(), "first image should be acquired");
            if (!ui.acquire_write(hub)) {
                throw std::runtime_error("second image is retired");
            }
            return first;
        });
    } catch (const std::runtime_error&) {
        caught = true;
    }
    expect(caught, "second image acquisition must throw in this test");
    expect(static_cast<bool>(hub.image_write(optics_id)),
           "partial acquisition must release the first storage lock");
    optics.retire().wait();
    surface.retire(1).wait();
    Corona::Ecs::destroy_image_entity(optics_id);
    Corona::Ecs::destroy_image_entity(ui_id);
    expect(Corona::Ecs::view<Corona::ImageDevice>().empty(),
           "retirement must leave no occupied slots");
}

void acquired_image_replaces_stale_frame_metadata() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage producer(handle);

    // Display has copied an event, but has not acquired its image yet.
    // Exercise shrinking, growing, and a viewport change without resizing.
    const ImageFrameMetadata updates[] = {
        {8, 960, 540, 20, 30, 900, 480},
        {9, 2560, 1440, 40, 50, 2400, 1300},
        {10, 1920, 1080, 60, 70, 1800, 900},
    };
    for (const auto& updated : updates) {
        struct Layer : ImageFrameMetadata {
            uint64_t first_present_boundary = 19;
        } snapshot;
        static_cast<ImageFrameMetadata&>(snapshot) = {7, 1920, 1080, 0, 0, 1920, 1080};
        {
            auto write = hub.image_write(handle);
            write->submit_receipt.serial = 7;
            write->metadata = snapshot;
        }
        const auto cached_publication = producer;

        // The producer replaces the frame in the same allocation before Display
        // acquires it. The cached publication remains valid across this update.
        {
            auto write = hub.image_write(handle);
            write->submit_receipt.serial = 42;
            write->metadata = updated;
        }
        auto access = cached_publication.acquire_write(hub, snapshot);
        expect(access && access->images()->submit_receipt.serial == 42, "Display should acquire the updated image");
        expect(snapshot.width == updated.width && snapshot.height == updated.height,
               "acquired image must not use the cached event's dimensions");
        expect(snapshot.frame_index == updated.frame_index,
               "consumption must identify the acquired frame rather than the cached event");
        expect(snapshot.viewport_x == updated.viewport_x &&
                   snapshot.viewport_y == updated.viewport_y &&
                   snapshot.viewport_width == updated.viewport_width &&
                   snapshot.viewport_height == updated.viewport_height,
               "acquired image must use its own viewport");
        expect(snapshot.first_present_boundary == 19,
               "refreshing image metadata must preserve the captured UI acknowledgement boundary");
        std::promise<void> started;
        auto acquiring = started.get_future();
        auto writer = std::async(std::launch::async, [&] {
            started.set_value();
            return hub.image_write(handle)->consumed_receipt.serial;
        });
        acquiring.wait();
        expect(writer.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout,
               "image and metadata must remain protected through Display receipt writeback");
        access->images()->consumed_receipt.serial = updated.frame_index;
        access.reset();
        expect(writer.get() == updated.frame_index, "next writer observes Display writeback");
    }
    producer.retire().wait();
    Corona::Ecs::destroy_image_entity(handle);
}

void missing_images_clear_cached_frame_metadata() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    PublishedImage producer(handle);
    const auto cached = producer;
    producer.retire().wait();
    Corona::Ecs::destroy_image_entity(handle);

    for (const auto& publication : {cached, PublishedImage{}}) {
        ImageFrameMetadata metadata{7, 1920, 1080, 20, 30, 1800, 900};
        expect(!publication.acquire_write(hub, metadata), "missing image must reject acquisition");
        expect(metadata.frame_index == 0 && metadata.width == 0 && metadata.height == 0 &&
                   metadata.viewport_x == 0 && metadata.viewport_y == 0 &&
                   metadata.viewport_width == 0 && metadata.viewport_height == 0,
               "missing image must not leave stale dimensions or viewport coordinates");
    }
}
}  // namespace

int main() {
    idle_eviction_rejects_cached_and_reused_handles();
    retirement_waits_for_image_access_and_receipt_writeback();
    layer_retirement_does_not_retire_the_surface_or_ui();
    partial_image_acquisition_releases_image_and_surface_leases();
    acquired_image_replaces_stale_frame_metadata();
    missing_images_clear_cached_frame_metadata();
    auto& hub = Corona::SharedDataHub::instance();
    expect(!PublishedImage{}.acquire_write(hub), "unpublished layers have no access");
    std::cout << "Published image lifecycle tests passed\n";
}