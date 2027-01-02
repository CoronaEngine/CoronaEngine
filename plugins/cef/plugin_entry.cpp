#include <application.h>
#include <presentation.h>
#include <html/dynamic_bridge.h>
#include <html/html_host.h>
#include <html/html_service.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

namespace {
using namespace Corona;
using namespace Corona::Html;
using Json = ScriptValue;
using Notify = std::function<void(Json)>;
const corona_application_api* app{};
const corona_editor_api* editor{};
const corona_presentation_api* output{};
void* subscription{};
void* owner_token{};

std::string rpc_endpoint() { return app->rpc_endpoint(); }
ScriptBinding open_session() {
    auto* session = editor->open();
    if (!session) throw std::runtime_error("Cannot open editor session");
    return [session = std::shared_ptr<void>(session, editor->close)](std::string_view op, const Json& params) {
        std::string reply;
        auto status = editor->call(session.get(), std::string(op).c_str(), params.dump().c_str(),
            [](void* p, const char* json) noexcept {
                try { *static_cast<std::string*>(p) = json; } catch (...) {}
            }, &reply);
        if (status != ABI_OK) throw std::runtime_error(reply);
        return Json::parse(reply);
    };
}
std::shared_ptr<void> watch_scene(int64_t scene, Notify notify) {
    auto callback = std::make_unique<Notify>(std::move(notify));
    auto* watch = editor->subscribe_owned(owner_token, scene, [](void* user, const char* text) noexcept {
        try { (*static_cast<Notify*>(user))(Json::parse(text)); } catch (...) {}
    }, callback.get(), [](void* p) { delete static_cast<Notify*>(p); });
    if (!watch) return {};
    callback.release();
    return std::shared_ptr<void>(watch, editor->unsubscribe_owned);
}

Input translate(const corona_window_input& e) {
    Modifiers mods{bool(e.shift), bool(e.control), bool(e.alt), bool(e.command),
                   bool(e.caps_lock), bool(e.num_lock), bool(e.left), bool(e.right), bool(e.middle)};
    Mouse m{e.x, e.y, mods};
    switch (e.kind) {
        case CORONA_FOCUS: return Focus{bool(e.focused)};
        case CORONA_CAPTURE_LOST: return CaptureLost{};
        case CORONA_MOVE: return MouseMove{m, bool(e.leave)};
        case CORONA_CLICK: return MouseClick{m, static_cast<MouseButton>(e.button), bool(e.released), e.count};
        case CORONA_WHEEL: return MouseWheel{m, e.dx, e.dy};
        case CORONA_KEY: return Key{e.virtual_key, e.native_code, char16_t(e.character), mods,
                                    bool(e.pressed), bool(e.repeat)};
        case CORONA_TEXT: return Text{std::string(e.utf8, e.length)};
        case CORONA_COMPOSITION:
            return Composition{std::string(e.utf8, e.length), e.composition_start,
                               e.composition_length, bool(e.utf16_offsets)};
        default: throw std::invalid_argument("Unknown input event");
    }
}

struct Page {
    corona_window_info window;
    ViewId view;
    Geometry sent{};
    bool visible = true;
    bool closing = false;
};
using KeyId = std::pair<uint32_t, uint64_t>;
KeyId key(corona_window w) { return {w.id, w.generation}; }
std::map<KeyId, Page> pages;
std::shared_ptr<HtmlService> service;

void feedback(corona_window w, const corona_window_feedback& event) {
    output->feedback(subscription, w, &event);
}
bool sync(Page& page) {
    if (page.closing) return false;
    auto& w = page.window;
    const bool visible = w.visible && w.width > 0 && w.height > 0 && w.pixel_width > 0 && w.pixel_height > 0;
    if (page.visible != visible) {
        if (!service->post(page.view, Visibility{visible})) return false;
        page.visible = visible;
    }
    if (!visible) return false;
    Geometry geometry{w.width, w.height, w.screen_x, w.screen_y,
                      float(w.pixel_width) / w.width, float(w.pixel_height) / w.height};
    if (page.sent == geometry) return true;
    if (!service->post(page.view, geometry)) return false;
    page.sent = geometry;
    return true;
}

abi_status ABI_CALL prepare(void*) noexcept {
    try {
        if (prepare_browser_for_host(app->argc, app->argv)) return ABI_INTERNAL;
        PageBindings bindings;
        if (editor) {
            bindings = {editor->file_dialog, open_session, watch_scene};
            configure_script_executor([](void (*task)()) { return editor->post_owned(owner_token, task) != 0; });
        }
        configure_page_bridge(app->entry, rpc_endpoint, std::move(bindings));
        service = create_html_service();
        if (service && service->prepare()) return ABI_OK;
    } catch (...) {}
    service.reset();
    return ABI_INTERNAL;
}
void ABI_CALL activate(void*) noexcept { service->activate(); }
void ABI_CALL stop(void*) noexcept {
    if (service) service->shutdown();
    pages.clear();
    service.reset();
}

void ABI_CALL opened(void*, const corona_window_info* w) noexcept {
    if (!app->entry[0]) return;
    try {
        auto& page = pages.try_emplace(key(w->key), Page{*w}).first->second;
        ViewDesc desc;
        desc.url = app->entry;
        desc.route = "/MainPage";
        desc.transparent = true;
        desc.transparent_routes = {"/", "/MainPage"};
        desc.parent_window = reinterpret_cast<uintptr_t>(w->native);
        desc.width = std::max(1, w->width);
        desc.height = std::max(1, w->height);
        page.view = service->create_view(std::move(desc));
        if (page.view && output->bind(subscription, w->key, 1) == ABI_OK) {
            sync(page);
            return;
        }
    } catch (...) {}
    feedback(w->key, {CORONA_REQUEST_CLOSE});
}
void ABI_CALL changed(void*, const corona_window_info* w) noexcept {
    try {
        auto it = pages.find(key(w->key));
        if (it == pages.end()) return;
        it->second.window = *w;
        sync(it->second);
    } catch (...) { feedback(w->key, {CORONA_REQUEST_CLOSE}); }
}
int ABI_CALL input(void*, corona_window w, const corona_window_input* event) noexcept {
    try {
        auto it = pages.find(key(w));
        if (it == pages.end()) return 1;
        const bool reset = event->kind == CORONA_CAPTURE_LOST || (event->kind == CORONA_FOCUS && !event->focused);
        if (!reset && !sync(it->second)) return 0;
        return service->post_input(it->second.view, translate(*event));
    } catch (...) { return 0; }
}
int ABI_CALL closing(void*, corona_window w) noexcept {
    auto it = pages.find(key(w));
    if (it == pages.end()) return 1;
    it->second.closing = true;
    if (it->second.view && service->close_view(it->second.view)) return 0;
    pages.erase(it);
    return 1;
}
uint32_t ABI_CALL wait_for_work(void*, uint32_t limit) noexcept {
    service->dispatch_pending();
    auto delay = service->prepare_wait(std::chrono::milliseconds(limit),
                                       [] { output->wake(subscription); });
    return uint32_t(std::max<int64_t>(0, delay.count()));
}
void ABI_CALL release_frame(void* lease) { delete static_cast<CpuFrameRef*>(lease); }
void ABI_CALL pump(void*) noexcept {
    service->pump();
    for (const auto& event : service->drain_events()) {
        auto it = std::find_if(pages.begin(), pages.end(), [&](const auto& pair) {
            return pair.second.view == event.view;
        });
        if (it == pages.end()) continue;
        const auto w = it->second.window.key;
        if (event.kind == Event::Kind::Closed || event.kind == Event::Kind::Failed) {
            if (it->second.closing) output->closed(subscription, w);
            else feedback(w, {CORONA_REQUEST_CLOSE});
            pages.erase(it);
        } else if (event.kind == Event::Kind::CaretChanged) {
            auto r = event.caret;
            feedback(w, {CORONA_CARET, 0, r.x, r.y, r.width, r.height});
        } else if (event.kind == Event::Kind::CursorChanged) {
            feedback(w, {CORONA_CURSOR, uint32_t(event.cursor)});
        }
    }
    for (auto& [id, page] : pages) {
        if (!sync(page)) continue;
        auto frame = service->take_latest_frame(page.view);
        if (!frame) continue;
        auto* lease = new (std::nothrow) CpuFrameRef(frame);
        if (!lease) continue;
        corona_surface_frame image{frame->sequence, frame->width, frame->height,
            frame->bgra.data(), frame->bgra.size(), lease, release_frame};
        output->submit(subscription, page.window.key, &image);
    }
}

abi_status ABI_CALL initialize(void*, const plugin_host_api* host, void* token,
                               const plugin_environment*) noexcept {
    if (!host || host->header.version != ABI_VERSION ||
        host->header.size < offsetof(plugin_host_api, plugin_version) || !host->get_service)
        return ABI_UNSUPPORTED;
    output = static_cast<const corona_presentation_api*>(host->get_service(
        token, CORONA_PRESENTATION_SERVICE, CORONA_PRESENTATION_VERSION, sizeof(*output)));
    app = static_cast<const corona_application_api*>(host->get_service(
        token, CORONA_APPLICATION_SERVICE, 1, sizeof(*app)));
    editor = static_cast<const corona_editor_api*>(host->get_service(
        token, CORONA_EDITOR_SERVICE, 1, sizeof(*editor)));
    if (!output || !app || (editor && (!editor->post_owned || !editor->subscribe_owned ||
                                      !editor->unsubscribe_owned))) return ABI_UNSUPPORTED;
    owner_token = token;
    const corona_presentation_client client{nullptr, prepare, activate, stop,
        opened, changed, input, closing, pump, wait_for_work};
    return output->subscribe(output->host, &client, &subscription);
}
abi_status ABI_CALL shutdown_backend(void*, const plugin_host_api*, void*) noexcept {
    stop(nullptr);
    configure_script_executor(nullptr);
    subscription = nullptr;
    owner_token = nullptr;
    app = nullptr;
    output = nullptr;
    editor = nullptr;
    return ABI_OK;
}
}  // namespace

extern "C" PLUGIN_EXPORT abi_status ABI_CALL plugin_entry(
    uint32_t version, plugin_desc* output_desc, uint32_t capacity) {
    if (version != ABI_VERSION) return ABI_UNSUPPORTED;
    if (!output_desc || capacity < sizeof(plugin_desc)) return ABI_INVALID_ARGUMENT;
    *output_desc = {};
    output_desc->header = {sizeof(plugin_desc), ABI_VERSION};
    output_desc->name = "cef";
    output_desc->version = "2.0";
    output_desc->initialize = &initialize;
    output_desc->shutdown = &shutdown_backend;
    return ABI_OK;
}
