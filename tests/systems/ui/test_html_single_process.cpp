#include <host/html/html_host.h>
#include <host/html/html_service.h>

#include <chrono>
#include <cstddef>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {
using namespace Corona::Html;
using namespace std::chrono_literals;
using Lease = std::shared_ptr<const Frame>;

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

template <class Predicate>
void wait_until(HtmlService& service, Predicate done, const std::string& reason) {
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    do {
        service.pump();
        if (done()) return;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(reason);
}

enum class Color { Red, Green };

bool matches(const Lease& frame, ViewId id, int width, int height, Color color) {
    if (!frame) return false;
    check(frame->view == id && frame->width > 0 && frame->height > 0 &&
              frame->bgra.size() == static_cast<std::size_t>(frame->width) * frame->height * 4,
          "invalid CPU frame or stale view generation");
    if (frame->width != width || frame->height != height) return false;
    const auto* pixel = frame->bgra.data() + (height / 2 * width + width / 2) * 4;
    return pixel[0] == 0 && pixel[1] == (color == Color::Green ? 255 : 0) &&
           pixel[2] == (color == Color::Red ? 255 : 0) && pixel[3] == 255;
}

Lease wait_for_frame(HtmlService& service, ViewId id, int width, int height, Color color) {
    Lease result;
    const auto expected = "view " + std::to_string(id.slot) + " expected " + std::to_string(width) +
                          "x" + std::to_string(height) + (color == Color::Green ? " green" : " red");
    std::string failure = expected + ", no new frame";
    wait_until(service, [&] {
        auto frame = service.take_latest_frame(id);
        if (frame) {
            failure = expected + ", got " + std::to_string(frame->width) + "x" +
                      std::to_string(frame->height) + " seq=" + std::to_string(frame->sequence);
        }
        if (!matches(frame, id, width, height, color)) return false;
        result = std::move(frame);
        return true;
    }, failure);
    return result;
}

#if defined(_WIN32)
// The application thread waits without pumping. The consumer uses only the
// public mailbox, including when it is the sole source of a new command.
void idle_host(HtmlService& service) {
    auto notification = std::make_shared<std::promise<std::thread::id>>();
    auto notified = notification->get_future();
    check(service.prepare_wait(30s, [notification] { notification->set_value(std::this_thread::get_id()); }) == 30s,
          "host wait still governed by CEF timers");
    auto consumer = std::async(std::launch::async, [&] {
        ViewDesc desc;
        desc.width = 80;
        desc.height = 60;
        desc.url = R"(data:text/html,<body style='margin:0;background:red' onmousedown="this.style.background='lime'"></body>)";
        auto id = service.create_view(desc);
        check(bool(id), "no view");
        auto await_color = [&](Color color) {
            const auto until = std::chrono::steady_clock::now() + 10s;
            do {
                auto image = service.take_latest_frame(id);
                if (matches(image, id, 80, 60, color)) return image;
                std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < until);
            throw std::runtime_error("no independent CPU frame");
        };
        const auto red = await_color(Color::Red);
        const Mouse mouse{10, 10, {}};
        check(service.post(id, Input{Focus{true}}) &&
              service.post(id, Input{MouseClick{mouse, MouseButton::Left, false, 1}}) &&
              service.post(id, Input{MouseClick{mouse, MouseButton::Left, true, 1}}), "input rejected");
        const auto green = await_color(Color::Green);
        check(green->sequence > red->sequence && red->bgra[2] == 255, "invalid independent output");
        check(service.close_view(id), "could not close browser");
        const auto until = std::chrono::steady_clock::now() + 5s;
        do {
            for (const auto& event : service.drain_events())
                if (event.view == id && event.kind == Event::Kind::Closed) return;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < until);
        throw std::runtime_error("no independent close acknowledgement");
    });
    consumer.get();
    check(notified.wait_for(1s) == std::future_status::ready && notified.get() != std::this_thread::get_id(),
          "browser output did not wake the native host");
    service.shutdown();
    std::cout << "Idle host: create, click, new CPU frame, close and shutdown completed\n";
}
#endif

void exercise(std::shared_ptr<HtmlService>& service) {
    ViewDesc desc;
    desc.width = 80;
    desc.height = 60;
    desc.url = "data:text/html,<body style='margin:0;background:red' "
               "onmousedown=\"this.style.background='lime'\"></body>";
    const auto id = service->create_view(desc);
    check(bool(id), "create failed");
    wait_until(*service, [&] {
        for (const auto& event : service->drain_events()) {
            check(event.kind != Event::Kind::Failed, "browser creation failed");
            if (event.view == id && event.kind == Event::Kind::Created) return true;
        }
        return false;
    }, "missing Created event");
    const auto red = wait_for_frame(*service, id, 80, 60, Color::Red);

    const Mouse mouse{10, 10, {}};
    check(service->post(id, Input{Focus{true}}) &&
              service->post(id, Input{MouseClick{mouse, MouseButton::Left, false, 1}}) &&
              service->post(id, Input{MouseClick{mouse, MouseButton::Left, true, 1}}),
          "input rejected");
    // Only the owner pumps. A consumer or producer must never execute CEF.
    std::thread non_owner([&] { service->pump(); });
    non_owner.join();
    auto green = wait_for_frame(*service, id, 80, 60, Color::Green);
    check(red->sequence < green->sequence, "click did not advance the frame sequence");

    check(service->post(id, Geometry{100, 70, 0, 0, 1, 1}), "resize rejected");
    const auto resized = wait_for_frame(*service, id, 100, 70, Color::Green);
    check(resized->sequence > green->sequence, "resize did not advance frame sequence");

    // All three images are now leased. A delayed resize must not overwrite one or
    // block another browser. Let the static page finish painting before releasing.
    check(service->post(id, Geometry{120, 80, 0, 0, 1, 1}), "second resize rejected");
    const auto other = service->create_view(desc);
    check(bool(other), "second view rejected");
    const auto other_red = wait_for_frame(*service, other, 80, 60, Color::Red);
    const auto until = std::chrono::steady_clock::now() + 250ms;
    while (std::chrono::steady_clock::now() < until) {
        service->pump();
        std::this_thread::sleep_for(2ms);
    }
    check(!service->take_latest_frame(id), "published a fourth leased frame");
    check(matches(red, id, 80, 60, Color::Red) && matches(green, id, 80, 60, Color::Green) &&
              matches(resized, id, 100, 70, Color::Green),
          "an in-flight image was overwritten");
    std::thread consumer([frame = std::move(green)]() mutable { frame.reset(); });
    consumer.join();
    // Deliberately send no more commands to drive repaint or publication.
    const auto resumed = wait_for_frame(*service, id, 120, 80, Color::Green);
    check(resumed->sequence > resized->sequence, "publication did not resume on lease return");
    std::cout << "After worker released lease, 100x70 #" << resized->sequence
              << " -> 120x80 #" << resumed->sequence << '\n';

    // Exceed two 128-command batches with discrete inputs. No additional posts
    // should be necessary to dispatch the final click on the second view.
    bool posted = false;
    std::thread producer([&] {
        for (int i = 0; i < 257; ++i) {
            if (!service->post(other, Input{CaptureLost{}})) return;
        }
        posted = service->post(other, Input{Focus{true}}) &&
                 service->post(other, Input{MouseClick{mouse, MouseButton::Left, false, 1}}) &&
                 service->post(other, Input{MouseClick{mouse, MouseButton::Left, true, 1}});
    });
    producer.join();
    check(posted, "input burst rejected");
    const auto other_green = wait_for_frame(*service, other, 80, 60, Color::Green);
    check(other_green->sequence > other_red->sequence, "input burst did not advance the second view");

    check(service->close_view(id), "close rejected");
    const auto early = service->create_view(desc);
    check(early.slot == id.slot && early.generation != id.generation && service->close_view(early),
          "immediate close of a reused slot failed");
    const auto replacement = service->create_view(desc);
    check(replacement.slot == early.slot && replacement.generation != early.generation,
          "replacement did not get a fresh generation");
    check(!service->post(id, Invalidate{}) && !service->close_view(early) &&
              !service->take_latest_frame(id) && !service->take_latest_frame(early),
          "retired view still accepted calls");
    bool first_closed = false, early_closed = false;
    wait_until(*service, [&] {
        for (const auto& event : service->drain_events()) {
            check(event.kind != Event::Kind::Failed, "a view failed during replacement");
            if (event.kind != Event::Kind::Closed) continue;
            if (event.view == id) first_closed = true;
            if (event.view == early) early_closed = true;
        }
        return first_closed && early_closed;
    }, "missing close acknowledgement for a retired generation");
    const auto replacement_red = wait_for_frame(*service, replacement, 80, 60, Color::Red);

    // Stop immediately after requesting one more view, without waiting for Created.
    const auto pending = service->create_view(desc);
    check(bool(pending), "last creation rejected");
    for (int i = 0; i < 300; ++i)
        check(service->post(pending, Input{CaptureLost{}}), "shutdown backlog rejected");
    service->shutdown();
    bool pending_closed = false;
    for (const auto& event : service->drain_events()) {
        if (event.view == pending && event.kind == Event::Kind::Closed) pending_closed = true;
    }
    check(pending_closed, "shutdown did not drain the last creation");
    check(!service->create_view(desc) && !service->post(other, Invalidate{}),
          "service still accepted work after shutdown");
    service.reset();
    check(matches(red, id, 80, 60, Color::Red) && matches(resumed, id, 120, 80, Color::Green) &&
              matches(other_red, other, 80, 60, Color::Red) &&
              matches(replacement_red, replacement, 80, 60, Color::Red),
          "CPU frame invalidated by close or shutdown");
    std::cout << "Shutdown drained the last creation and preserved outstanding CPU frames\n";
}
}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Html;
    if (auto rc = initialize_for_process(argc, argv)) return *rc;
    const std::string_view option = argc > 1 ? argv[1] : "";
    if (option == "--reject-shared-texture") {
        auto cpu = create_html_service();
        if (!cpu->start()) return 0;
        cpu->shutdown();
        std::cerr << "Single-process service accepted the shared texture transport\n";
        return 1;
    }
    auto service = create_html_service();
    if (!service || !service->start()) return 1;
    if (option == "--stop-on-start") {
        // There may be no views or paint callbacks to drive shutdown.
        service->shutdown();
        service->shutdown();
        return service->start() ? 1 : 0;
    }
    try {
#if defined(_WIN32)
        if (option == "--idle-host") {
            idle_host(*service);
            return 0;
        }
#endif
        exercise(service);
    } catch (const std::exception& e) {
        std::cerr << "HtmlSingleProcessTests: " << e.what() << '\n';
        if (service) service->shutdown();
        return 1;
    }
    return 0;
}
