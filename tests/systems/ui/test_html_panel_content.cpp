#include <host/html/html_panel_content.h>
#include <host/html/html_service.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace Corona::Html;
using namespace std::chrono_literals;
namespace Panels = Corona::Panels;
constexpr ViewId home{1, 3}, camera{2, 4};

void check(bool ok, const char* message) {
    if (ok) return;
    std::fprintf(stderr, "HtmlPanelContentTests: %s\n", message);
    std::exit(1);
}

struct FakeService final : HtmlService {
    int lifecycle_calls = 0;
    int pumps = 0;
    std::vector<ViewDesc> opened;
    std::vector<ViewId> closed;
    ViewId target{};
    Command command{};
    bool accept = true;
    std::function<void()> wake;
    Corona::CpuFrameMailbox frames{camera};

    bool start() override { ++lifecycle_calls; return true; }
    void activate() override { ++lifecycle_calls; }
    void shutdown() override { ++lifecycle_calls; }
    void dispatch_pending() override {}
    void pump() override { ++pumps; }
    std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                           std::function<void()> notify) override {
        check(limit == 16ms, "presentation deadline lost");
        wake = std::move(notify);
        return 5ms;
    }
    ViewId create_view(ViewDesc desc) override {
        opened.push_back(std::move(desc));
        return opened.size() == 1 ? home : camera;
    }
    bool post(ViewId id, Command value) override {
        target = id;
        command = std::move(value);
        return accept;
    }
    bool close_view(ViewId id) override {
        closed.push_back(id);
        return true;
    }
    std::vector<Event> drain_events() override {
        check(pumps == 1, "expected a host notification acknowledgement before draining");
        return {{Event::Kind::CaretChanged, home, {3, 8, 1, 17}}};
    }
    Corona::ImageSource image_source(ViewId id) override {
        return id == camera ? frames.source() : Corona::ImageSource{};
    }
    Corona::CpuFrameReader acquire_frame_reader(ViewId id) override {
        check(id == camera, "reader requested for wrong view");
        return frames.acquire_reader();
    }
    std::shared_ptr<const Frame> take_latest_frame(ViewId id) override {
        check(id == camera, "frame requested for wrong view");
        return frames.take_unbound();
    }
};
}  // namespace

int main() {
    auto service = std::make_shared<FakeService>();
    const std::string path = __FILE__;
    auto content = create_panel_content(service, path);
    check(content && content->open({800, 600, 123}) == home, "home handle lost");
    bool notified = false;
    check(content->prepare_wait(16ms, [&] { notified = true; }) == 5ms && service->wake,
          "wait or wake callback lost");
    service->wake();
    check(notified && service->pumps == 0, "host wake must only signal");
    const auto events = content->poll_events();
    check(events.size() == 1 && events.front().kind == Panels::Event::Kind::CaretChanged &&
          events.front().view == home && events.front().caret.x == 3, "caret update lost");
    check(content->open({420, 520, 456}) == camera && service->opened.size() == 2,
          "second workspace handle lost");
    const auto& page = service->opened[0];
    const auto& panel = service->opened[1];
    check(page.url == path && page.route == "/MainPage" && page.width == 800 && page.height == 600 &&
          page.parent_window == 123 && page.transparent &&
          page.transparent_routes == std::vector<std::string>{"/", "/MainPage"}, "invalid home view");
    check(panel.url == path && panel.route == "/MainPage" && panel.width == 420 && panel.height == 520 &&
          panel.parent_window == 456 && panel.transparent && panel.transparent_routes == page.transparent_routes,
          "invalid camera view");

    const Panels::Geometry geometry{480, 360, 10, 20, 2, 2};
    check(content->set_geometry(camera, geometry) && service->target == camera &&
          std::get<Geometry>(service->command) == geometry, "geometry lost");
    check(content->set_visible(home, false) && service->target == home &&
          !std::get<Visibility>(service->command).visible, "visibility lost");
    check(content->post_input(camera, Panels::Text{"abc"}) && service->target == camera &&
          std::get<Panels::Text>(std::get<Input>(service->command)).utf8 == "abc", "input lost");
    service->accept = false;
    check(!content->post_input(home, Panels::Focus{true}) && !content->set_visible(camera, false) &&
          !content->set_geometry(home, geometry), "queue rejection hidden");

    const auto lease = std::make_shared<Frame>(Frame{camera, 5, 1, 1, {1, 2, 3, 255}});
    check(service->frames.publish(lease), "publication failed");
    auto reader = content->acquire_frame_reader(camera);
    check(reader.take_latest() == lease && !reader.take_latest(), "frame lease copied or replayed");
    const auto next = std::make_shared<Frame>(Frame{camera, 6, 1, 1, {4, 5, 6, 255}});
    check(reader && reader.view() == camera && service->frames.publish(next) &&
          !content->acquire_frame_reader(camera) && !service->take_latest_frame(camera) &&
          reader.take_latest() == next, "bound reader lost its exclusive frame lease");
    content->close(camera);
    content->close(home);
    content.reset();
    check(service->closed == std::vector<ViewId>{camera, home}, "views not closed exactly once");
    check(service->lifecycle_calls == 0, "adapter took ownership of the HTML runtime");
    return 0;
}
