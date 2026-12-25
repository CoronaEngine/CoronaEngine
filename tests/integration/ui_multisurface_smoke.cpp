#include <SDL3/SDL.h>
#include <ecs/structural_commands.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/single_process.h>

#include <systems/display/display_system.h>
#include <systems/common/image/presentation_events.h>
#include <kernel/core/kernel_context.h>
#include <core/shared_data_hub.h>
#include <kernel/system/systems_thread.h>
#include <functional>
#include <future>
#include <mutex>
#include <type_traits>
#include <systems/common/shader_layouts.h>
#include <systems/common/image/image_reader.h>
#include <systems/common/cpu_frame_mailbox.h>
#include "../../src/systems/display/presentation_surface.h"

#include <cstdlib>
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Systems {
struct DisplayPixelTest {
    // Exercise the same image adapters, layer ordering and dispatch used by
    // actual windows with both output encodings, independent of desktop WSI.
    static bool matrix(DisplaySystem& display, const ImageSource& gray_gpu, const ImageSource& red_gpu,
                       bool gpu_lower, bool gpu_upper, bool encode) {
        CpuFrameMailbox gray({21, 1}), red({22, 1});
        if (!gray.publish(std::make_shared<CpuUiFrame>(CpuUiFrame{{21, 1}, 1, 1, 1, {128, 128, 128, 255}})) ||
            !red.publish(std::make_shared<CpuUiFrame>(CpuUiFrame{{22, 1}, 1, 1, 1, {0, 0, 128, 128}})))
            return false;
        DisplaySystem::Window target;
        target.output = HardwareImage(3, 1, HardwareImage::Format::RGBA16_FLOAT,
                                      HardwareImage::Usage::SampledStorageImage);
        // Assign the upper layer to slot zero. A 1:1 rectangle at the origin
        // must stay 1x1 even though it matches the source dimensions exactly.
        auto& upper = target.layers[0];
        upper.binding.order = 10;
        if (gpu_upper) upper.binding.placement = ImagePlacement::FrameViewport;
        upper.reader = ImageReader(gpu_upper ? red_gpu : red.source());
        auto& lower = target.layers[1];
        lower.reader = ImageReader(gpu_lower ? gray_gpu : gray.source());
        DisplaySystem::Inputs inputs{upper.reader.acquire(target.queue), lower.reader.acquire(target.queue)};
        if (!inputs[0] || !inputs[1]) return false;
        display.submit_composite(target, inputs, 3, 1, encode);
        using Pixel = std::array<uint16_t, 4>;
        std::vector<Pixel> pixels(3);
        auto readback = HardwareBuffer::readback(target.output.transferByteSize());
        const auto done = target.queue.stream() << target.output.copyTo(readback) << Gpu::commit();
        target.queue.drain();
        if (!done.serial || !readback.copyToData(pixels)) return false;
        if (upper.reader.receipt().uploads != !gpu_upper || lower.reader.receipt().uploads != !gpu_lower)
            return false;
        // Independent IEC 61966-2-1 reference. Coverage 128/255 over encoded
        // gray 0.5 (float) or 128/255 (byte). Values are IEEE binary16 bits.
        const auto over = gpu_lower ? (encode ? Pixel{0x3a6c, 0x35c3, 0x35c3, 0x3c00}
                                                : Pixel{0x38de, 0x2ed3, 0x2ed3, 0x3c00})
                                    : (encode ? Pixel{0x3a6d, 0x35c9, 0x35c9, 0x3c00}
                                              : Pixel{0x38e0, 0x2ee1, 0x2ee1, 0x3c00});
        const uint16_t bg = gpu_lower ? (encode ? 0x3800 : 0x32d9) : (encode ? 0x3804 : 0x32e8);
        for (unsigned x = 0; x < pixels.size(); ++x) {
            const auto expected = gpu_upper && x > 0 ? Pixel{bg, bg, bg, 0x3c00} : over;
            for (unsigned i = 0; i < 4; ++i) {
                if (std::abs(int(pixels[x][i]) - expected[i]) > 2) {
                    std::cerr << "layer matrix lowerGPU=" << gpu_lower << " upperGPU=" << gpu_upper
                              << " encode=" << encode << " x=" << x << " channel=" << i
                              << " expected=" << expected[i] << " actual=" << pixels[x][i] << '\n';
                    return false;
                }
            }
        }
        return true;
    }
    static auto pipeline() { return DisplaySystem::create_composite_pipeline(); }
    static auto& state(DisplaySystem& display, WindowKey key) {
        return display.windows_.at(key);
    }
    static auto surface(DisplaySystem& display, WindowKey key) {
        auto& window = state(display, key);
        return DisplayDetail::query_presentation_surface(window.native, *window.displayer);
    }
    static auto output(DisplaySystem& display, WindowKey key) {
        auto& window = state(display, key);
        return std::pair{window.output, window.last_receipt};
    }
    static void replace_displayer(DisplaySystem& display, WindowKey key) {
        // Keep the same surface, dimensions, format and address of the wrapper.
        auto& window = state(display, key);
        Gpu::Queue::wait_completed(window.last_receipt);
        window.displayer.emplace(DisplayDetail::horizon_native_window(window.native));
    }
};
}

namespace {

constexpr int kSkip = 77;

bool verify_surface_format_policy() {
    using namespace Corona::Systems::DisplayDetail;
    return presentation_surface_encodes_srgb(VK_FORMAT_B8G8R8A8_SRGB) &&
           presentation_surface_encodes_srgb(VK_FORMAT_R8G8B8A8_SRGB) &&
           !presentation_surface_encodes_srgb(VK_FORMAT_R8G8B8A8_UNORM);
}

// Control one real DAG owner deterministically. The SDL thread can resize
// windows between frames and continues to service native WSI messages.
class DisplayDriver final : public Corona::Kernel::IDagTail {
public:
    explicit DisplayDriver(Corona::Systems::DisplaySystem& display)
        : display_(display), thread_({.tick_rate = 480, .tail = this}) {}
    ~DisplayDriver() override { stop(); }
    bool start() { return thread_.prepare() && thread_.start(); }
    void stop() { thread_.stop(); }
    std::string_view get_name() const override { return "Display"; }
    bool dag_enter() override { return display_.dag_enter(); }
    void dag_leave() override { display_.dag_leave(); }
    void dag_step(Corona::Kernel::DagSceneState) override {
        std::function<void()> call;
        {
            std::lock_guard lock(mutex_);
            call.swap(pending_);
        }
        if (call) call();
    }
    template<class F>
    auto invoke(F fn) {
        auto task = std::make_shared<std::packaged_task<std::invoke_result_t<F>()>>(std::move(fn));
        auto result = task->get_future();
        {
            std::lock_guard lock(mutex_);
            pending_ = [task] { (*task)(); };
        }
        while (result.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready) SDL_PumpEvents();
        return result.get();
    }
    void update(Corona::Kernel::DagSceneState state = Corona::Kernel::DagSceneState::Complete) {
        invoke([&] { display_.dag_step(state); });
    }
private:
    Corona::Systems::DisplaySystem& display_;
    std::mutex mutex_;
    std::function<void()> pending_;
    Corona::Kernel::SystemsThread thread_;
};

// Run on the DAG. Deliberately interrupt an in-place GPU write after the
// native submission, before publishing metadata for the new frame.
bool verify_image_readers(const Corona::Systems::Detail::PublishedImage& publication,
                          Corona::EntityId handle, const HardwareBuffer& staging) {
    using namespace Corona;
    auto& hub = SharedDataHub::instance();
    Gpu::Queue queue;
    ImageReader gpu(publication.source());
    if (gpu.closed() || !ImageReader(publication.source()).closed()) return false;
    {
        auto skipped = gpu.acquire(queue);
        if (!skipped || skipped->metadata().frame_index != 1) return false;
    }
    if (hub.image_write(handle)->consumed_receipt.serial) return false;
    auto lease = gpu.acquire(queue);
    if (!lease) return false;
    auto pixels = HardwareBuffer::readback(lease->image().transferByteSize());
    queue.wait(lease->ready());
    const auto read = queue.stream() << lease->image().copyTo(pixels) << Gpu::commit();
    lease->consumed(read);
    Gpu::Submission partial;
    {
        auto writer = publication.begin_overwrite(hub);
        if (!writer || writer->images()->consumed_receipt.serial != read.serial) return false;
        queue.wait(writer->images()->consumed_receipt);
        partial = queue.stream() << staging.copyTo(writer->images()->image) << Gpu::commit();
        writer->images()->submit_receipt = partial;
        // Simulate the early return between resolve and overlay.
    }
    if (gpu.acquire(queue) || gpu.closed()) return false;
    {
        auto writer = publication.begin_overwrite(hub);
        if (!writer || writer->images()->submit_receipt.serial != partial.serial) return false;
        auto& image = *writer->images();
        queue.wait(partial);
        image.submit_receipt = queue.stream() << staging.copyTo(image.image) << Gpu::commit();
        image.metadata = {3, 32, 16, 1, 2, 16, 8};
    }
    auto recovered = gpu.acquire(queue);
    if (!recovered || recovered->metadata().viewport_x != 1 ||
        recovered->metadata().frame_index != 3 || recovered->ready().serial == partial.serial) return false;
    auto retiring = publication.retire();
    if (!gpu.closed() || !ImageReader(publication.source()).closed()) return false;
    recovered.reset();
    retiring.wait();

    CpuFrameMailbox mailbox({9, 2});
    auto source = mailbox.source();
    if (!source.same_source(mailbox.source()) || source.same_source(publication.source())) return false;
    ImageReader cpu(source);
    if (cpu.closed() || mailbox.acquire_reader() || !ImageReader(source).closed() || cpu.acquire(queue))
        return false;
    auto publish = [&](std::uint64_t sequence, int width) {
        return mailbox.publish(std::make_shared<CpuUiFrame>(
            CpuUiFrame{{9, 2}, sequence, width, 1, std::vector<uint8_t>(width * 4, 255)}));
    };
    if (!publish(1, 2) || !publish(2, 2)) return false;
    for (int pass = 0; pass < 4; ++pass) {
        if (pass >= 2 && !publish(pass + 1, pass)) return false;
        auto frame = cpu.acquire(queue);
        if (!frame || frame->metadata().frame_index != std::max(2, pass + 1) ||
            frame->metadata().description.format != ImageFormat::Bgra8Unorm) return false;
        auto data = HardwareBuffer::readback(frame->image().transferByteSize());
        queue.wait(frame->ready());
        frame->consumed(queue.stream() << frame->image().copyTo(data) << Gpu::commit());
    }
    queue.drain();
    mailbox.close();
    return cpu.receipt().uploads == 3 && cpu.closed() && !cpu.acquire(queue);
}

bool verify_display_pixels(DisplayDriver& driver, Corona::Systems::DisplaySystem& display, const std::string& test_case) try {
    namespace Gpu = Corona::Gpu;
    using namespace Corona::Systems;
    const bool cpu_html = test_case == "cpu-html" || test_case == "combined" || test_case == "ui-only";
    const bool present_cache = test_case == "present-cache";
    const uint32_t width = present_cache ? 1920 : 32;
    const uint32_t height = present_cache ? 1080 : 16;
    const bool scene_only = test_case == "scene-only" || present_cache;
    const bool ui_only = test_case == "ui-only";
    const bool shader_srgb = test_case == "shader-srgb";
    const bool shader_unorm = test_case == "shader-unorm";
    const bool direct_shader = shader_srgb || shader_unorm;
    bool encode_output_srgb = shader_unorm;
    std::pair<HardwareImage, Gpu::Submission> capture;
    // Optional differential capture. Measure from native window creation.
    const auto* capture_path = std::getenv("CORONA_DISPLAY_CAPTURE");
    const auto start = std::chrono::steady_clock::now();
    const auto window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>(
        SDL_CreateWindow("Corona UI pixel regression", width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_BORDERLESS), SDL_DestroyWindow);
    if (!window) {
        std::cerr << "UI pixel regression: cannot create capture window\n";
        return false;
    }
    const auto properties = SDL_GetWindowProperties(window.get());
    auto* surface = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    auto& manager = UI::SdlWindowManager::instance();
    if (!manager.adopt_main_window(window.get())) return false;
    bool cleanup_failed = false;
    std::uintptr_t scene_handle = 0;
    Detail::PublishedImage scene_publication;
    const auto retire_surface = [&](SDL_Window*) noexcept {
        try {
            manager.request_remove_surface(surface, std::chrono::milliseconds(0));
            driver.update();
            if (!manager.request_remove_surface(surface, std::chrono::milliseconds(0)) ||
                !manager.forget_main_window()) cleanup_failed = true;
        } catch (...) {
            std::cerr << "UI pixel regression: failed to retire Display surface\n";
            cleanup_failed = true;
        }
        if (scene_handle != 0) {
            try {
                scene_publication.retire().wait();
                auto& storage = Corona::SharedDataHub::instance();
                if (auto image = storage.image_write(scene_handle)) {
                    if (image->submit_receipt.serial != 0) Gpu::Queue::wait_completed(image->submit_receipt);
                    // Acknowledging retirement must also finish the composite
                    // while this producer still owns its read receipt.
                    if (const auto& completion = image->consumed_receipt.data) {
                        std::lock_guard lock(completion->mutex);
                        if (!completion->completed) {
                            std::cerr << "Display left composite cleanup to the scene producer\n";
                            cleanup_failed = true;
                        }
                    }
                    *image = Corona::ImageDevice{};
                }
                Corona::Ecs::destroy_image_entity(scene_handle);
                scene_handle = 0;
            } catch (...) {
                std::cerr << "UI pixel regression: failed to retire scene image\n";
                cleanup_failed = true;
            }
        }
    };
    // Retire Display before the native window, including exception paths.
    std::unique_ptr<SDL_Window, decltype(retire_surface)> surface_cleanup(window.get(), retire_surface);
    driver.update();
    Gpu::Queue upload_executor;

    // Optics publishes display-encoded values in a float image. The real
    // Display composite must decode these before the SRGB swapchain encodes
    // its output, including where the UI layer is completely transparent.
    using Pixel = std::array<uint16_t, 4>;
    std::vector<Pixel> scene_pixels(width * height, Pixel{0x3800, 0x3800, 0x3800, 0x3c00});
    HardwareImage scene(width, height, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::SampledStorageImage);
    const auto scene_staging = HardwareBuffer(std::as_bytes(std::span(scene_pixels)), HardwareBuffer::Usage::StorageBuffer);
    const auto scene_receipt = upload_executor.stream()
                               << scene_staging.copyTo(scene)
                               << Gpu::commit();
    auto& image_storage = Corona::SharedDataHub::instance();
    scene_handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
    scene_publication = Detail::PublishedImage(scene_handle);
    if (auto image_device = image_storage.image_write(scene_handle)) {
        *image_device = Corona::ImageDevice{};
        image_device->image = scene;
        image_device->submit_receipt = scene_receipt;
        image_device->metadata = {1, width, height, 0, 0, width, height};
    } else {
        std::cerr << "UI pixel regression: cannot publish scene image\n";
        return false;
    }
    if (test_case == "image-reader") {
        const bool ok = driver.invoke([&] { return verify_image_readers(scene_publication, scene_handle, scene_staging); });
        surface_cleanup.reset();
        return ok && !cleanup_failed;
    }
    const auto key = manager.find_by_surface(surface)->key();
    auto& events = Corona::PresentationEvents::instance();
    if (test_case == "layer-matrix") {
        using namespace Corona;
        const auto upper_handle = Ecs::create_image_entity(Ecs::CreateImagePayload{});
        Detail::PublishedImage red(upper_handle);
        if (auto image = image_storage.image_write(upper_handle)) {
            image->image = HardwareImage(1, 1, HardwareImage::Format::RGBA8_UNORM, HardwareImage::Usage::SampledImage);
            const std::array<uint8_t, 4> bytes{255, 0, 0, 128};
            image->submit_receipt = upload_executor.stream() << image->image.copyFrom(bytes.data()) << Gpu::commit();
            image->metadata = {1, 1, 1, 0, 0, 1, 1, {ImageFormat::Rgba8Unorm, ImageTransfer::Linear, ImageAlpha::Straight}};
        }
        const bool ok = driver.invoke([&] {
            for (unsigned i = 0; i < 8; ++i)
                if (!DisplayPixelTest::matrix(display, scene_publication.source(), red.source(), i & 1u,
                                              i & 2u, i & 4u)) return false;
            return true;
        });
        red.retire().wait();
        upload_executor.drain();
        Ecs::destroy_image_entity(upper_handle);
        surface_cleanup.reset();
        return ok && !cleanup_failed;
    }
    if (test_case == "layer-lifecycle") {
        using namespace Corona;
        using Status = WindowResult::Status;
        CpuFrameMailbox old({11, 1}), next({11, 2});
        const auto bind = [&](std::uint64_t revision, ImageSource source) {
            LayerBindingChanged binding{key, LayerId::First, revision, source};
            const auto ticket = binding.first_present_ticket.emplace();
            if (!events.submit(std::move(binding))) throw std::runtime_error("Closed presentation inbox");
            return ticket;
        };
        const auto first = bind(1, old.source());
        driver.update();
        if (first.is_ready() || old.acquire_reader()) return false;
        const auto replacement = bind(2, next.source());
        const auto stale = bind(1, old.source());
        if (!next.publish(std::make_shared<CpuUiFrame>(CpuUiFrame{{11, 2}, 1, 1, 1, {0, 0, 255, 255}})))
            return false;
        driver.update();
        const auto status = [](const auto& ticket, auto expected) {
            return ticket.result() && ticket.result()->status == expected;
        };
        if (!status(first, Status::Cancelled) || !status(stale, Status::Cancelled) ||
            !status(replacement, Status::Succeeded) || !old.acquire_reader() || next.acquire_reader()) return false;
        const auto output = [&] { return driver.invoke([&] { return DisplayPixelTest::output(display, key); }); };
        const auto visible = output().second.serial;
        const auto unbind = bind(3, {});
        driver.update();
        const auto cleared = output();
        if (!next.acquire_reader() || !status(unbind, Status::Cancelled) ||
            !visible || visible == cleared.second.serial) return false;
        driver.update();
        if (output().second.serial != cleared.second.serial) return false;
        using Color = std::array<uint16_t, 4>;
        std::vector<Color> colors(width * height);
        auto data = HardwareBuffer::readback(cleared.first.transferByteSize());
        upload_executor.wait(cleared.second);
        Gpu::Queue::wait_completed(upload_executor.stream() << cleared.first.copyTo(data) << Gpu::commit());
        if (!data.copyToData(colors) || !std::all_of(colors.begin(), colors.end(), [](const auto& color) {
                return color == Color{0, 0, 0, 0x3c00};
            })) return false;
        surface_cleanup.reset();
        return !cleanup_failed;
    }
    if (!ui_only && !direct_shader) {
        Corona::LayerBindingChanged bind{key, Corona::LayerId::First, 1, scene_publication.source()};
        bind.requires_successful_step = true;
        if (!events.submit(std::move(bind))) return false;
    }

    // Each scripted step can composite at most once for this window. A new
    // output receipt counts the step even if presentation subsequently fails.
    // Sample just one continuously bound layer to count successful presents.
    uint64_t last_serial = 0, composites = 0, uploads = 0;
    std::vector<std::chrono::steady_clock::time_point> presents;
    using State = Corona::Kernel::DagSceneState;
    const auto update = [&](State state = State::Complete) {
        driver.invoke([&] {
            display.dag_step(state);
            if (!present_cache && (!capture_path || !*capture_path)) return;
            const auto end = std::chrono::steady_clock::now();
            const auto& target = DisplayPixelTest::state(display, key);
            if (target.last_receipt.serial != last_serial) {
                last_serial = target.last_receipt.serial;
                ++composites;
            }
            const auto layer = cpu_html ? Corona::LayerId::Second : Corona::LayerId::First;
            const auto receipt = target.layers[static_cast<unsigned>(layer)].reader.receipt();
            uploads = receipt.uploads;
            if (receipt.presents == presents.size() + 1) presents.push_back(end);
            if (receipt.presents != presents.size()) throw std::runtime_error("Discontinuous presentation count");
        });
    };
    Corona::CpuFrameMailbox mailbox({7, 9});
    if (cpu_html) {
        Corona::LayerBindingChanged bind{key, Corona::LayerId::Second, 1, mailbox.source(), 1};
        const auto ticket = bind.first_present_ticket.emplace();
        if (!Corona::PresentationEvents::instance().submit(std::move(bind))) return false;

        // Half-resolution premultiplied BGRA8. The two translucent stripes
        // distinguish linear blending from sampling premultiplied sRGB as-is.
        auto frame = std::make_shared<Corona::CpuUiFrame>();
        frame->view = {7, 9};
        frame->sequence = 1;
        frame->width = width / 2;
        frame->height = height / 2;
        for (int y = 0; y < frame->height; ++y) {
            for (int x = 0; x < frame->width; ++x) {
                using Bgra = std::array<uint8_t, 4>;
                const auto color = x < 4 ? Bgra{} : x < 8 ? Bgra{0, 0, 128, 128}
                    : x < 12 ? Bgra{0, 64, 0, 128} : Bgra{255, 0, 0, 255};
                frame->bgra.insert(frame->bgra.end(), color.begin(), color.end());
            }
        }
        const std::weak_ptr<const Corona::CpuUiFrame> lease = frame;
        if (!SDL_HideWindow(window.get()) || !mailbox.publish(std::move(frame))) return false;
        update();
        const auto receipt = [&] { return display.try_layer_receipt(key, Corona::LayerId::Second).value(); };
        if (ticket.is_ready() || receipt().uploads || lease.expired()) return false;
        if (!SDL_ShowWindow(window.get())) return false;
        const auto present = [&](Corona::Kernel::DagSceneState state, uint64_t count) {
            for (int attempt = 0; attempt < 100; ++attempt) {
                SDL_PumpEvents();
                update(state);
                if (receipt().presents >= count) return true;
            }
            return false;
        };
        if (!present(State::Complete, 1) || !ticket.result() ||
            ticket.result()->status != Corona::WindowResult::Status::Succeeded ||
            !lease.expired() || receipt().presented != 1 || receipt().uploads != 1) return false;
        update(State::Paused);
        if (receipt().presents != 1 || receipt().uploads != 1) return false;
        if (!ui_only) {
            // Drop a failed scene and restore it without a new HTML paint.
            if (!present(State::Failed, 2)) return false;
            update(State::Complete);
            if (receipt().presents != 2) return false; // interrupted publication stays invalid
            {
                auto writing = scene_publication.begin_overwrite(image_storage);
                auto& image = *writing->images();
                upload_executor.wait(image.consumed_receipt);
                image.submit_receipt = upload_executor.stream() << scene_staging.copyTo(scene) << Gpu::commit();
                image.metadata = {2, width, height, 0, 0, width, height};
            }
            if (!present(State::Complete, 3) || receipt().uploads != 1) return false;
        }
    } else if (direct_shader) {
        // Run both output encodings regardless of the hardware swapchain format.
        capture = driver.invoke([&] {
            std::vector<std::array<uint8_t, 4>> pixels(width * height);
            for (uint32_t y = 0; y < height; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                    if (x >= 8 && x < 16) pixels[y * width + x] = {0, 0, 0, 128};
                    if (x >= 16 && x < 24) pixels[y * width + x] = {128, 128, 128, 255};
                }
            }
            HardwareImage ui(width, height, HardwareImage::Format::RGBA8_UNORM, HardwareImage::Usage::SampledImage);
            HardwareImage output(width, height, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::StorageImage);
            const auto ui_receipt = upload_executor.stream() << ui.copyFrom(pixels.data()) << Gpu::commit();
            using namespace Corona::Gpu::Stages;
            const auto pipeline = DisplayPixelTest::pipeline();
            const Corona::ImageDescription data{Corona::ImageFormat::Bgra8Unorm, Corona::ImageTransfer::SRGB,
                                                Corona::ImageAlpha::Premultiplied};
            const DisplayPush params{{0, 0, width, height, 0, 0, width, height},
                                     {0, data.sample_flags(), width, height, 0, 0, width, height},
                                     0, width, height, shader_unorm ? 1u : 0u};
            upload_executor.wait(scene_receipt);
            upload_executor.wait(ui_receipt);
            const auto done = upload_executor.stream() << pipeline.dispatch(
                groups8x8(width, height), parameterBytes(params), bindDisplay(scene, ui, output)) << Gpu::commit();
            return std::pair{output, done};
        });
    } else {
        for (int frame = 0; frame < 5; ++frame) {
            if (present_cache && frame == 2) driver.invoke([&] { DisplayPixelTest::replace_displayer(display, key); });
            if (test_case == "scene-only" && frame == 2) SDL_SetWindowSize(window.get(), width + 16, height + 16);
            if (test_case == "scene-only" && frame == 3) SDL_SetWindowSize(window.get(), width, height);
            SDL_PumpEvents();
            if (test_case == "scene-only" && (frame == 2 || frame == 3)) {
                const auto native = driver.invoke([&] { return DisplayPixelTest::surface(display, key); });
                const uint32_t expected_width = frame == 2 ? width + 16 : width;
                const uint32_t expected_height = frame == 2 ? height + 16 : height;
                if (native.extent.width != expected_width || native.extent.height != expected_height) {
                    std::cerr << "UI pixel regression: Display native extent did not resize/restore\n";
                    return false;
                }
            }
            if (present_cache && frame == 4) {
                // Publish real producer submissions for this constant diagnostic.
                // Reusing one receipt would correctly hit Display's frame cache.
                if (auto image_device = image_storage.image_write(scene_handle)) {
                    if (image_device->consumed_receipt.serial != 0) {
                        upload_executor.wait(image_device->consumed_receipt);
                    }
                    image_device->submit_receipt = upload_executor.stream()
                                                   << scene_staging.copyTo(scene)
                                                   << Gpu::commit();
                    image_device->metadata.frame_index = frame + 1;
                } else {
                    std::cerr << "UI pixel regression: cannot publish next scene frame\n";
                    return false;
                }
            }
            // Resize and same-size replacement must invalidate the present cache.
            update();
            if (present_cache) {
                // Only the first frame, replacement and new scene (steps 0, 2, 4)
                // should produce new output. Each must also reach the swapchain.
                const auto expected = static_cast<uint64_t>(frame / 2 + 1);
                if (!last_serial || composites != expected || presents.size() != expected) {
                    std::cerr << "Unexpected display work at tick " << frame << ": "
                              << composites << " composites, " << presents.size() << " presents\n";
                    return false;
                }
            }
        }
    }
    if (!direct_shader) {
        const auto presentation = driver.invoke([&] { return DisplayPixelTest::surface(display, key); });
        encode_output_srgb = !DisplayDetail::presentation_surface_encodes_srgb(presentation.format.format);
        capture = driver.invoke([&] { return DisplayPixelTest::output(display, key); });
    }
    std::vector<Pixel> pixels(width * height);
    HardwareBuffer readback(width * height, sizeof(Pixel), HardwareBuffer::Usage::StorageBuffer);
    HardwareExecutor transfer;
    capture.second.wait_on(transfer);
    (transfer << capture.first.copyTo(readback)).commit().wait();
    const bool captured = readback.copyToData(pixels);
    surface_cleanup.reset();
    if (cleanup_failed) return false;
    if (!captured) {
        std::cerr << "UI pixel regression: no complete frame capture\n";
        return false;
    }
    if (capture_path && *capture_path) {
        std::ofstream file(capture_path, std::ios::binary);
        const auto data = std::as_bytes(std::span(pixels));
        file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        file.close();
        if (!file) throw std::runtime_error("Cannot save display capture");
        std::cout << "DisplayCapture start_ns="
                  << std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count()
                  << " width=" << width << " height=" << height << " encoded=" << encode_output_srgb
                  << " uploads=" << uploads << " composites=" << composites << " presents=" << presents.size() << '\n';
        for (const auto end : presents)
            std::cout << "DisplayPresent end_ns="
                      << std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch()).count() << '\n';
    }
    const auto expect_pixel = [&](uint32_t x, uint32_t y, Pixel expected) {
        const auto& actual = pixels[y * width + x];
        if (actual != expected) {
            std::cerr << "UI pixel regression: (" << x << "," << y << ") expected half-float bits "
                      << expected[0] << "," << expected[1] << "," << expected[2] << "," << expected[3]
                      << " but got " << actual[0] << "," << actual[1] << "," << actual[2] << "," << actual[3] << '\n';
            return false;
        }
        return true;
    };
    constexpr uint16_t one = 0x3c00;  // IEEE 754 binary16 encoding of 1.0.
    // IEC 61966-2-1: encoded 0.5 corresponds to linear 0.2140411405;
    // use its precomputed binary16 value, not a CPU copy of the shader math.
    constexpr uint16_t linear_gray = 0x32d9;
    const auto expect_gray = [&](uint32_t x, uint32_t y, uint16_t expected, const char* label) {
        const auto& actual = pixels[y * width + x];
        const bool matches = actual[3] == one &&
            actual[0] >= expected - 1 && actual[0] <= expected + 1 &&
            actual[1] >= expected - 1 && actual[1] <= expected + 1 &&
            actual[2] >= expected - 1 && actual[2] <= expected + 1;
        if (!matches) {
            std::cerr << "UI pixel regression " << test_case << ": " << label
                      << " expected half bits " << expected << " (+/-1 ULP), got "
                      << actual[0] << "," << actual[1] << "," << actual[2] << "," << actual[3] << '\n';
        } else {
            std::cout << "UI pixel regression " << test_case << ": " << label
                      << " verified half bits " << actual[0] << " (expected " << expected << ")\n";
        }
        return matches;
    };
    if (ui_only) {
        return expect_pixel(2, 8, {0, 0, 0, one}) &&
               expect_pixel(27, 8, {0, 0, one, one}) &&
               pixels[8 * width + 11][0] > 0 && pixels[8 * width + 11][2] == 0;
    }
    if (cpu_html) {
        // Reference half floats for 128/255 coverage on encoded 0.5 gray.
        // At the two scaled boundaries the right texel contributes 25%.
        const auto expect_near = [&](int x, Pixel linear, Pixel encoded) {
            const auto expected = encode_output_srgb ? encoded : linear;
            const auto& actual = pixels[8 * width + x];
            for (int channel = 0; channel < 4; ++channel)
                if (std::abs(int(actual[channel]) - expected[channel]) > 2) return expect_pixel(x, 8, expected);
            return true;
        };
        return expect_gray(2, 8, encode_output_srgb ? 0x3800 : linear_gray, "transparent HTML") &&
               expect_near(7,  {0x3501, 0x31fd, 0x31fd, one}, {0x38c2, 0x3784, 0x3784, one}) &&
               expect_near(11, {0x38de, 0x2ed3, 0x2ed3, one}, {0x3a6c, 0x35c3, 0x35c3, one}) &&
               expect_near(15, {0x37bb, 0x3045, 0x2ed3, one}, {0x39cb, 0x366a, 0x35c3, one}) &&
               expect_near(19, {0x2ed3, 0x32d9, 0x2ed3, one}, {0x35c3, 0x3800, 0x35c3, one}) &&
               expect_pixel(27, 8, {0, 0, one, one});
    }
    if (direct_shader) {
        // Reference values for black at alpha 128/255 and gray byte 128.
        return expect_gray(4, 8, shader_unorm ? 0x3800 : linear_gray, "transparent UI") &&
               expect_gray(12, 8, shader_unorm ? 0x35c3 : 0x2ed3, "50% black UI") &&
               expect_gray(20, 8, shader_unorm ? 0x3804 : 0x32e8, "opaque gray UI");
    }
    return scene_only && expect_gray(20, 8, encode_output_srgb ? 0x3800 : linear_gray, "scene without UI");
} catch (const std::exception& error) {
    std::cerr << "UI pixel regression setup failed: " << error.what() << '\n';
    return false;
}

void destroy_windows(std::vector<SDL_Window*>& windows) {
    for (auto* window : windows) {
        if (window) SDL_DestroyWindow(window);
    }
    windows.clear();
}

int run_smoke(const std::string& pixel_case = "combined", bool lifecycle = true) {
    if (std::getenv("CORONA_RUN_GPU_SMOKE") == nullptr ||
        std::string(std::getenv("CORONA_RUN_GPU_SMOKE")) != "1") {
        std::cout << "UiMultiSurfaceSmoke skipped; set CORONA_RUN_GPU_SMOKE=1 to enable\n";
        return kSkip;
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::cerr << "UiMultiSurfaceSmoke skipped: SDL_Init failed: " << SDL_GetError() << '\n';
        return kSkip;
    }
    auto& kernel = Corona::Kernel::KernelContext::instance();
    if (!kernel.initialize()) {
        std::cerr << "UiMultiSurfaceSmoke skipped: KernelContext initialization failed\n";
        SDL_Quit();
        return kSkip;
    }

    std::vector<SDL_Window*> windows;
    auto* main_window = SDL_CreateWindow("Corona UI multisurface smoke", 320, 240,
                                         SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    if (!main_window) {
        std::cerr << "UiMultiSurfaceSmoke skipped: main SDL window failed: " << SDL_GetError() << '\n';
        SDL_Quit();
        return kSkip;
    }
    windows.push_back(main_window);

    // Registration supplies SystemBase's context, which is used when Display
    // acknowledges consumed Optics frames. Keep updates synchronous in this test.
    auto display_system = std::make_shared<Corona::Systems::DisplaySystem>();
    kernel.system_manager()->register_system(display_system);
    auto& display = *display_system;
    if (!kernel.system_manager()->initialize_all()) {
        std::cerr << "UiMultiSurfaceSmoke failed: DisplaySystem initialization failed\n";
        destroy_windows(windows);
        kernel.shutdown();
        SDL_Quit();
        return 1;
    }
    DisplayDriver driver(display);
    if (!driver.start()) {
        kernel.shutdown();
        destroy_windows(windows);
        SDL_Quit();
        return 1;
    }
    const bool pixels_passed = verify_display_pixels(driver, display, pixel_case);
    if (!pixels_passed || !lifecycle) {
        driver.stop();
        kernel.shutdown();
        destroy_windows(windows);
        SDL_Quit();
        if (pixels_passed) std::cout << "UI pixel regression passed: " << pixel_case << '\n';
        return pixels_passed ? 0 : 1;
    }
    auto& manager = Corona::Systems::UI::SdlWindowManager::instance();
    if (!manager.adopt_main_window(main_window)) return 1;
    auto* main_surface = manager.main_surface();
    driver.update();
    const auto register_secondary = [&](int size) -> void* {
        auto* window = SDL_CreateWindow("Corona UI secondary", size, size,
                                        SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
        if (!window) return nullptr;
        windows.push_back(window);
        if (!manager.adopt_platform_window(window)) return nullptr;
        return Corona::Systems::UI::native_surface_from_sdl_window(window);
    };
    const auto retire = [&](const std::vector<void*>& surfaces) {
        for (auto* surface : surfaces)
            manager.request_remove_secondary_window(surface, std::chrono::milliseconds(0));
        driver.update();
        for (auto* surface : surfaces) {
            if (!manager.request_remove_secondary_window(surface, std::chrono::milliseconds(0))) return false;
            manager.forget_platform_window(SDL_GetWindowID(manager.find_by_surface(surface)->window));
        }
        while (windows.size() > 1) {
            SDL_DestroyWindow(windows.back());
            windows.pop_back();
        }
        return true;
    };
    for (const int count : {1, 3, 16}) {
        std::vector<void*> surfaces;
        std::vector<std::unique_ptr<Corona::CpuFrameMailbox>> mailboxes;
        std::vector<Corona::WindowTicket> tickets;
        for (int i = 1; i < count; ++i) {
            auto* surface = register_secondary(128);
            if (!surface) return 1;
            surfaces.push_back(surface);
            const auto* window = manager.find_by_surface(surface);
            Corona::UiViewId id{static_cast<uint32_t>(i), window->generation};
            auto mailbox = std::make_unique<Corona::CpuFrameMailbox>(id);
            Corona::LayerBindingChanged bind{window->key(), Corona::LayerId::Second, 1, mailbox->source(), 1};
            tickets.push_back(bind.first_present_ticket.emplace());
            if (!Corona::PresentationEvents::instance().submit(std::move(bind))) return 1;
            auto image = std::make_shared<Corona::CpuUiFrame>(Corona::CpuUiFrame{id, 1, 1, 1, {192, 64, 32, 255}});
            if (!mailbox->publish(image) || !SDL_ShowWindow(window->window)) return 1;
            mailboxes.emplace_back(std::move(mailbox));
        }
        for (int attempt = 0; attempt < 100; ++attempt) {
            driver.update();
            if (std::all_of(tickets.begin(), tickets.end(), [](const auto& t) { return t.is_ready(); })) break;
        }
        for (const auto& ticket : tickets)
            if (!ticket.result() || ticket.result()->status != Corona::WindowResult::Status::Succeeded)
                return 1;
        if (!retire(surfaces)) return 1;
    }

    SDL_SetWindowSize(main_window, 640, 480);
    SDL_MinimizeWindow(main_window);
    SDL_RestoreWindow(main_window);
    driver.update();
    for (int cycle = 0; cycle < 100; ++cycle) {
        auto* surface = register_secondary(96);
        if (!surface) return 1;
        driver.update();
        if (!retire({surface})) return 1;
    }
    std::vector<void*> live_surfaces;
    for (int i = 0; i < 3; ++i) {
        auto* surface = register_secondary(128);
        if (!surface) return 1;
        live_surfaces.push_back(surface);
    }
    driver.update();

    // No more Display updates. The first request cannot complete yet.
    // stop() must drain it, and a retry must observe the same ticket.
    const bool queued = manager.adopt_main_window(main_window) &&
        !manager.request_remove_surface(main_surface, std::chrono::milliseconds(0));
    driver.stop();
    const bool retired = queued &&
        manager.request_remove_surface(main_surface, std::chrono::milliseconds(0));
    for (void* surface : live_surfaces) {
        if (!manager.request_remove_secondary_window(surface, std::chrono::milliseconds(0))) return 1;
        manager.forget_platform_window(SDL_GetWindowID(manager.find_by_surface(surface)->window));
    }
    if (!manager.forget_main_window()) return 1;
    kernel.shutdown();
    destroy_windows(windows);
    SDL_Quit();
    if (!retired) {
        std::cerr << "Display stop did not complete the outstanding removal\n";
        return 1;
    }
    std::cout << "UiMultiSurfaceSmoke passed: 1/3/16, burst, resize/minimize/restore, 100 cycles, shutdown drain\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (!Corona::Host::enforce_single_process() || !verify_surface_format_policy()) return 1;
    if (argc == 2 && std::string(argv[1]) == "--surface-format-policy") return 0;
    if (argc == 3 && std::string(argv[1]) == "--display-pixels") return run_smoke(argv[2], false);
    return run_smoke();
}
