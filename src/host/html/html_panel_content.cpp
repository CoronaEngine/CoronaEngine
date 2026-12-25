#include "html_panel_content.h"

#include "html_service.h"

#include <horizon/core/logging.h>
#include <utils/path_utils.h>

#include <filesystem>
#include <utility>

namespace Corona::Html {
namespace {

class HtmlPanelContent final : public Panels::PanelContent {
   public:
    HtmlPanelContent(std::shared_ptr<HtmlService> service, std::string frontend_path)
        : service_(std::move(service)), frontend_path_(std::move(frontend_path)) {}

    ViewId open(const Panels::PanelSpec& panel) override {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(Utils::utf8_to_path(frontend_path_), ec)) {
            CFW_LOG_WARNING("UI frontend missing at {}", frontend_path_);
            return {};
        }
        ViewDesc desc;
        desc.url = frontend_path_;
        desc.route = "/MainPage";
        desc.width = panel.width;
        desc.height = panel.height;
        desc.parent_window = panel.parent_window;
        desc.transparent = true;
        desc.transparent_routes = {"/", "/MainPage"};
        return service_->create_view(std::move(desc));
    }

    void close(ViewId view) override { service_->close_view(view); }

    bool post_input(ViewId view, Input input) override {
        return service_->post_input(view, std::move(input));
    }

    bool set_geometry(ViewId view, Geometry geometry) override {
        return service_->post(view, geometry);
    }

    bool set_visible(ViewId view, bool visible) override {
        return service_->post(view, Visibility{visible});
    }

    std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                           std::function<void()> notify) override {
#if !defined(_WIN32)
        // Deliver geometry queued by the last layout before the host sleeps.
        service_->dispatch_pending();
#endif
        return service_->prepare_wait(limit, std::move(notify));
    }

    std::vector<Event> poll_events() override {
        // Acknowledge the current wake BEFORE draining, so a concurrent paint
        // can wake the next wait. Only non-Windows hosts advance CEF here.
        service_->pump();
        return service_->drain_events();
    }

    ImageSource image_source(ViewId view) override {
        return service_->image_source(view);
    }

    CpuFrameReader acquire_frame_reader(ViewId view) override {
        return service_->acquire_frame_reader(view);
    }

   private:
    std::shared_ptr<HtmlService> service_;
    std::string frontend_path_;
};

}  // namespace

std::unique_ptr<Panels::PanelContent> create_panel_content(std::shared_ptr<HtmlService> service,
                                                         std::string frontend_path) {
    if (!service || frontend_path.empty()) return {};
    // A scene-only Player may not ship a web frontend.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(Utils::utf8_to_path(frontend_path), ec)) return {};
    return std::make_unique<HtmlPanelContent>(std::move(service), std::move(frontend_path));
}

}  // namespace Corona::Html
