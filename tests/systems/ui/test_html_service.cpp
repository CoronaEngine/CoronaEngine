#include <host/html/html_host.h>
#include <host/html/html_service.h>

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#if defined(_WIN32)
#include <include/cef_task.h>
#include <semaphore>
#endif

namespace {
using namespace Corona::Html;
using namespace std::chrono_literals;

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

#if defined(_WIN32)
class PauseBrowser final : public CefTask {
   public:
    void Execute() override {
        owner = std::this_thread::get_id();
        entered.release();
        resume.acquire();
    }
    std::thread::id owner;
    std::binary_semaphore entered{0}, resume{0};
    IMPLEMENT_REFCOUNTING(PauseBrowser);
};
#endif

template <class Predicate>
void pump_until(HtmlService& service, Predicate done, const std::string& reason) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    do {
        service.pump();
        if (done()) return;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(reason);
}

void exercise(HtmlService& service) {
    ViewDesc desc;
    desc.width = 80;
    desc.height = 60;
    desc.url = "data:text/html,<body style='margin:0;background:red' "
               "onmousedown=\"this.style.background='lime'\"></body>";
    const auto id = service.create_view(desc);
    check(bool(id), "create failed");
    auto reader = service.acquire_frame_reader(id);
    check(reader && reader.view() == id && !service.acquire_frame_reader(id),
          "reader was not bound exclusively");
    bool created = false;
    auto wait_for_paint = [&](int width, int height, int channel) {
        std::shared_ptr<const Frame> frame;
        const auto expected = "expected " + std::to_string(width) + "x" + std::to_string(height) +
                              (channel == 2 ? " red" : " green");
        std::string failure = expected + ", no new frame";
        pump_until(service, [&] {
            for (const auto& event : service.drain_events())
                if (event.view == id && event.kind == Event::Kind::Created) created = true;
            check(!service.take_latest_frame(id), "unbound API consumed a bound view");
            frame = reader.take_latest();
            if (!frame) return false;
            check(frame->view == id && frame->bgra.size() == frame->width * frame->height * 4,
                  "invalid frame metadata");
            failure = expected + ", got " + std::to_string(frame->width) + "x" + std::to_string(frame->height) +
                      " seq=" + std::to_string(frame->sequence) + " G=" + std::to_string(frame->bgra[1]) +
                      " R=" + std::to_string(frame->bgra[2]);
            return frame->width == width && frame->height == height &&
                   frame->bgra[channel] == 255 && frame->bgra[3 - channel] == 0 &&
                   frame->bgra[0] == 0 && frame->bgra[3] == 255;
        }, failure);
        return frame;
    };
    auto red = wait_for_paint(80, 60, 2);
    check(created, "missing Created");
    if (auto next = reader.take_latest())
        check(next->sequence > red->sequence, "duplicate frame");

    bool posted = false;
    std::thread producer([&] {
        const Mouse mouse{10, 10, {}};
        posted = service.post(id, Input{Focus{true}}) &&
                 service.post(id, Input{MouseClick{mouse, MouseButton::Left, false, 1}}) &&
                 service.post(id, Input{MouseClick{mouse, MouseButton::Left, true, 1}});
    });
    producer.join();
    check(posted, "input rejected");
    auto green = wait_for_paint(80, 60, 1);
    check(red->sequence < green->sequence && red->bgra[2] == 255, "in-flight paint changed");

    check(service.post(id, Geometry{90, 66, 0, 0, 1, 1}) &&
          service.post(id, Geometry{100, 70, 0, 0, 1, 1}), "resize rejected");
    auto resized = wait_for_paint(100, 70, 1);
    check(service.post(id, Geometry{120, 80, 0, 0, 1, 1}), "second resize rejected");
    for (int i = 0; i < 50; ++i) {
        service.pump();
        check(!reader.take_latest(), "exceeded three leased frames");
        std::this_thread::sleep_for(2ms);
    }
    green.reset();
    auto resumed = wait_for_paint(120, 80, 1);
    check(resumed->sequence > resized->sequence, "publication did not resume");

    // Keep two old snapshots in flight. With the reader stalled, publication
    // must reclaim the pending slot and publish the newest geometry.
    resized.reset();
    for (const int width : {130, 140}) {
        check(service.post(id, Geometry{width, 80, 0, 0, 1, 1}), "resize rejected");
        pump_until(service, [&] {
            auto image = reader.peek_latest();
            return image && image->width == width && image->height == 80;
        }, "paint stopped while reader was stalled");
    }
    Corona::CpuFrameRef newest;
    pump_until(service, [&] {
        newest = reader.take_latest();
        return newest && newest->width == 140 && newest->height == 80 && newest->bgra[1] == 255;
    }, "reader did not coalesce pending paints");
    check(service.close_view(id), "close rejected");
    check(reader.closed() && !reader.take_latest() &&
          !service.acquire_frame_reader(id) && newest->bgra[1] == 255, "retirement invalidated a lease");
#if defined(_WIN32)
    CefRefPtr<PauseBrowser> pause = new PauseBrowser;
    struct Release {
        CefRefPtr<PauseBrowser> task;
        void release() {
            if (task) task->resume.release();
            task = nullptr;
        }
        ~Release() { release(); }
    } release{pause};
    check(!CefCurrentlyOn(TID_UI), "native host still owns the CEF loop");
    check(CefPostTask(TID_UI, pause) && pause->entered.try_acquire_for(5s), "CEF did not run independently");
    check(pause->owner != std::this_thread::get_id(), "browser task ran on host");
#endif
    const auto early = service.create_view(desc);
    check(early.slot == id.slot && early.generation != id.generation, "slot was not versioned");
    check(!service.post(id, Invalidate{}) && !service.close_view(id) &&
          !service.take_latest_frame(id), "retired generation accepted");
    // Fill the input queue without pumping. Adjacent moves replace one another,
    // discrete inputs have an explicit limit, and close always gets through.
    for (std::size_t i = 0; i <= HtmlService::max_pending_commands; ++i) {
        check(service.post(early, Input{MouseMove{{int(i), 10, {}}}}), "motion did not coalesce");
    }
    check(service.post(early, Input{MouseMove{{4, 10, {.shift = true}}}}), "modified motion rejected");
    // Changing modifiers creates a second move. Coalescing it would leave
    // an extra slot available for the last text event below.
    for (std::size_t i = 2; i < HtmlService::max_pending_commands; ++i)
        check(service.post(early, Input{Text{"x"}}), "input rejected before capacity");
    check(!service.post(early, Input{Text{"y"}}), "full mailbox accepted input");
    check(service.post(early, Input{Key{65, 0, 0, {}, false}}) &&
          service.post(early, Input{MouseClick{{10, 10, {}}, MouseButton::Left, true, 1}}) &&
          service.post(early, Input{Composition{"", 0, 0}}) &&
          service.post(early, Input{CaptureLost{}}),
          "a full mailbox rejected a release or IME cancellation");
    check(!service.post(early, Input{Key{65, 0, 0, {}, true}}), "press consumed release capacity");
    std::size_t extra = 0;
    while (extra < HtmlService::max_pending_commands && service.post(early, Input{CaptureLost{}})) ++extra;
    check(extra < HtmlService::max_pending_commands, "unbounded release reserve");
    check(service.post(early, Input{Focus{false}}) && service.post(early, Input{Focus{false}}),
          "saturated mailbox rejected the final reset");
    check(service.close_view(early), "early close rejected");
    auto replacement = service.create_view(desc);
#if defined(_WIN32)
    release.release();
    pause = nullptr;
#endif
    bool closed_first = false, closed_early = false;
    std::atomic<bool> painted = false;
    auto replacement_reader = service.acquire_frame_reader(replacement);
    check(bool(replacement_reader), "reader unavailable after slot reuse");
    std::jthread consumer([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            auto image = replacement_reader.take_latest();
            if (image && image->view == replacement && image->bgra[2] == 255 && image->bgra[1] == 0) {
                painted = true;
                return;
            }
            std::this_thread::sleep_for(1ms);
        }
    });
    pump_until(service, [&] {
        for (const auto& event : service.drain_events()) {
            if (event.kind != Event::Kind::Closed) continue;
            if (event.view == id) closed_first = true;
            if (event.view == early) closed_early = true;
        }
        return closed_first && closed_early && painted;
    }, "close or replacement timed out");
    consumer.join();
    // A second independent document receives focus, pre-edit and UTF-8 commit.
    // Use a visible pixel to observe the DOM through the public frame API.
    desc.url = "data:text/html;charset=utf-8,<body style='margin:0;background:blue'>"
               "<input autofocus style='width:45px' "
               "oninput=\"if(this.value=='%E4%B8%AD')document.body.style.background='lime'\">";
    auto editor = service.create_view(desc);
    auto wait_for_background = [&](int channel) {
        pump_until(service, [&] {
            auto frame = service.take_latest_frame(editor);
            if (!frame || frame->width != 80 || frame->height != 60) return false;
            const auto* pixel = frame->bgra.data() + (50 * 80 + 65) * 4;
            return pixel[channel] == 255 && pixel[1 - channel] == 0 && pixel[2] == 0;
        }, "IME document did not show the expected background");
    };
    wait_for_background(0);
    service.post(replacement, Input{Focus{false}});
    service.post(editor, Input{Focus{true}});
    service.post(editor, Input{MouseClick{{10, 10, {}}, MouseButton::Left, false, 1}});
    service.post(editor, Input{MouseClick{{10, 10, {}}, MouseButton::Left, true, 1}});
    service.post(editor, Input{Composition{"zhong", 0, 5}});
    service.post(editor, Input{Text{"中"}});
    wait_for_background(1);
    // Pin the CPU colour contract to real CEF bytes. The half-intensity
    // green differentiates premultiplication in encoded and linear space.
    desc.transparent = true;
    desc.url = "data:text/html,<body style='margin:0'>"
               "<div style='height:20px;background:rgba(255,0,0,0.5)'></div>"
               "<div style='height:20px;background:rgba(0,128,0,0.5)'></div>";
    const auto colours = service.create_view(desc);
    pump_until(service, [&] {
        const auto frame = service.take_latest_frame(colours);
        if (!frame || frame->width != 80 || frame->height != 60) return false;
        const auto* r = frame->bgra.data() + 4 * (10 * 80 + 10);
        const auto* g = r + 4 * 20 * 80;
        if (!r[2] || !g[1]) return false;
        std::cout << "CEF red R/A=" << int(r[2]) << '/' << int(r[3])
                  << " green G/A=" << int(g[1]) << '/' << int(g[3]) << '\n';
        return r[0] == 0 && r[1] == 0 && r[2] == r[3] && r[3] >= 127 && r[3] <= 128 &&
               g[0] == 0 && g[2] == 0 && g[1] >= 63 && g[1] <= 65 &&
               g[3] == r[3] && (g + 4 * 20 * 80)[3] == 0;
    }, "unexpected CEF premultiplied BGRA8 colours");
    service.shutdown();  // Leave views open to exercise shutdown.
    check(replacement_reader.closed() && !replacement_reader.take_latest() &&
          red->bgra[2] == 255 && !service.post(replacement, Invalidate{}) &&
          !service.create_view(desc), "invalid state after shutdown");
}
}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Html;
    if (auto rc = initialize_for_process(argc, argv)) return *rc;
    auto service = create_html_service();
    if (!service->start()) return 1;
    try {
        exercise(*service);
    } catch (const std::exception& e) {
        std::cerr << "HtmlService: " << e.what() << '\n';
        service->shutdown();
        return 1;
    }
    return 0;
}
