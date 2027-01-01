#include <host/application_services.h>
#include <host/plugin_host/plugin_host.h>
#include <host/services/presentation.h>
#include <core/engine_extensions.h>
#include <systems/common/cpu_frame_mailbox.h>
#include <systems/common/image/presentation_events.h>
#include <systems/common/window/window_events.h>

#include <atomic>
#include <list>
#include <map>
#include <mutex>
#include <thread>

namespace Corona::Host {
namespace {
using State = Kernel::SystemState;
using namespace WindowInput;

corona_window encode(WindowKey k) { return {k.id, k.generation}; }
WindowKey decode(corona_window k) { return {k.id, k.generation}; }
corona_window_info describe(const WindowInfo& window) {
    const auto& g = window.geometry;
    return {encode(window.key), window.native, window.primary, g.visible,
            g.width, g.height, g.pixel_width, g.pixel_height, g.screen_x, g.screen_y};
}
corona_window_input encode_input(const Input& input) {
    corona_window_input out{};
    auto modifiers = [&](Modifiers m) {
        out.shift = m.shift;
        out.control = m.control;
        out.alt = m.alt;
        out.command = m.command;
        out.caps_lock = m.caps_lock;
        out.num_lock = m.num_lock;
        out.left = m.left;
        out.right = m.right;
        out.middle = m.middle;
    };
    std::visit([&](const auto& event) {
        using T = std::decay_t<decltype(event)>;
        if constexpr (std::is_same_v<T, Focus>) {
            out.kind = CORONA_FOCUS;
            out.focused = event.focused;
        } else if constexpr (std::is_same_v<T, CaptureLost>) {
            out.kind = CORONA_CAPTURE_LOST;
        } else if constexpr (std::is_same_v<T, Key>) {
            out.kind = CORONA_KEY;
            out.virtual_key = event.virtual_key;
            out.native_code = event.native_code;
            out.character = event.character;
            out.pressed = event.pressed;
            out.repeat = event.repeat;
            modifiers(event.modifiers);
        } else if constexpr (std::is_same_v<T, Text> || std::is_same_v<T, Composition>) {
            out.utf8 = event.utf8.data();
            out.length = event.utf8.size();
            out.kind = CORONA_TEXT;
            if constexpr (std::is_same_v<T, Composition>) {
                out.kind = CORONA_COMPOSITION;
                out.composition_start = event.start;
                out.composition_length = event.length;
                out.utf16_offsets = event.utf16_offsets;
            }
        } else {
            out.x = event.mouse.x;
            out.y = event.mouse.y;
            modifiers(event.mouse.modifiers);
            if constexpr (std::is_same_v<T, MouseMove>) {
                out.kind = CORONA_MOVE;
                out.leave = event.leave;
            } else if constexpr (std::is_same_v<T, MouseClick>) {
                out.kind = CORONA_CLICK;
                out.button = static_cast<int>(event.button);
                out.count = event.count;
                out.released = event.released;
            } else {
                out.kind = CORONA_WHEEL;
                out.dx = event.dx;
                out.dy = event.dy;
            }
        }
    }, input);
    return out;
}

struct Client;
struct Surface {
    Client* owner{};
    uint64_t revision{};
    std::unique_ptr<CpuFrameMailbox> mailbox;
    std::optional<WindowTicket> first_present;
};
struct Windows {
    std::map<WindowKey, Surface> slots;
    std::vector<WindowFeedback> feedback;
};

struct Client {
    Windows& windows;
    corona_presentation_client api;
    std::shared_ptr<PluginSession> session;
    bool available() const { return !session || session->active; }
    bool ready() const { return prepared && available(); }
    const std::thread::id owner = std::this_thread::get_id();
    bool prepared{};
    std::map<WindowKey, WindowTicket> retiring;
    std::mutex mutex;
    std::function<void()> signal;
    bool pending{};

    static void ABI_CALL wake(void* handle) noexcept {
        if (!handle) return;
        auto& self = *static_cast<Client*>(handle);
        try {
            std::function<void()> notify;
            {
                std::lock_guard lock(self.mutex);
                self.pending = true;
                notify = std::move(self.signal);
            }
            if (notify) notify();
        } catch (...) {}
    }
    void retire() {
        if (!prepared) return;
        prepared = false;
        for (auto& [key, slot] : windows.slots)
            if (slot.owner == this) unbind(this, encode(key));
        PluginShutdownGuard guard(session ? session->name : "client", "presentation.stop");
        api.stop(api.user);
        for (auto& [key, ticket] : retiring) ticket.succeed();
        retiring.clear();
    }
    void pump() {
        if (!ready()) {
            retire();
            return;
        }
        {
            std::lock_guard lock(mutex);
            pending = false;
            signal = {};
        }
        api.pump(api.user);
    }
    uint32_t wait(uint32_t ms, const std::function<void()>& notify) {
        {
            std::lock_guard lock(mutex);
            if (pending) return 0;
            signal = notify;
        }
        return api.prepare_wait ? std::min(ms, api.prepare_wait(api.user, ms)) : ms;
    }

    template<class Fn>
    static abi_status access(void* handle, corona_window id, Fn fn) noexcept {
        auto* self = static_cast<Client*>(handle);
        if (!self) return ABI_INVALID_ARGUMENT;
        if (self->owner != std::this_thread::get_id()) return ABI_WRONG_THREAD;
        const auto key = decode(id);
        auto it = self->windows.slots.find(key);
        if (it == self->windows.slots.end()) return ABI_STALE_HANDLE;
        try { return fn(*self, key, it->second); }
        catch (...) { return ABI_OUT_OF_MEMORY; }
    }
    static abi_status ABI_CALL bind(void* handle, corona_window id, int32_t order) {
        return access(handle, id, [order](Client& self, WindowKey key, Surface& slot) {
            if (slot.owner) return ABI_NOT_READY;
            auto mailbox = std::make_unique<CpuFrameMailbox>(UiViewId{key.id, key.generation});
            LayerBindingChanged binding{key, LayerId::Second, ++slot.revision, mailbox->source(), order};
            slot.first_present = binding.first_present_ticket.emplace();
            if (!PresentationEvents::instance().submit(std::move(binding))) slot.first_present.reset();
            slot.owner = &self;
            slot.mailbox = std::move(mailbox);
            return ABI_OK;
        });
    }
    static abi_status ABI_CALL unbind(void* handle, corona_window id) {
        return access(handle, id, [](Client& self, WindowKey key, Surface& slot) {
            if (slot.owner != &self) return ABI_STALE_HANDLE;
            slot.owner = nullptr;
            slot.mailbox.reset();
            slot.first_present.reset();
            (void)PresentationEvents::instance().submit(
                LayerBindingChanged{key, LayerId::Second, ++slot.revision, {}});
            return ABI_OK;
        });
    }
    static abi_status ABI_CALL submit(void* handle, corona_window id, const corona_surface_frame* f) noexcept {
        if (!f || !f->release) return ABI_INVALID_ARGUMENT;
        if (!f->pixels || !f->sequence || f->width <= 0 || f->height <= 0 ||
            f->bytes > UINT32_MAX || f->bytes != uint64_t(f->width) * f->height * 4) {
            f->release(f->lease);
            return ABI_INVALID_ARGUMENT;
        }
        try {
            // shared_ptr calls its deleter even if control block allocation fails.
            std::shared_ptr<const void> lease(f->pixels, [release=f->release, p=f->lease](const void*) {
                release(p);
            });
            return access(handle, id, [&](Client& self, WindowKey key, Surface& slot) {
                if (slot.owner != &self) return ABI_STALE_HANDLE;
                auto frame = std::make_shared<CpuUiFrame>();
                frame->view = {key.id, key.generation};
                frame->sequence = f->sequence;
                frame->width = f->width;
                frame->height = f->height;
                frame->borrowed = {f->pixels, f->bytes};
                frame->lease = std::move(lease);
                return slot.mailbox->publish(std::move(frame)) ? ABI_OK : ABI_INVALID_ARGUMENT;
            });
        } catch (...) { return ABI_OUT_OF_MEMORY; }
    }
    static abi_status ABI_CALL feedback(void* handle, corona_window id, const corona_window_feedback* value) {
        if (!value) return ABI_INVALID_ARGUMENT;
        return access(handle, id, [&](Client& self, WindowKey key, Surface&) {
            WindowFeedback out{.window=key};
            switch (value->kind) {
                case CORONA_CARET: out.caret = Rect{value->x, value->y, value->width, value->height}; break;
                case CORONA_CURSOR:
                    if (value->cursor > CORONA_CURSOR_HIDDEN) return ABI_INVALID_ARGUMENT;
                    out.cursor = static_cast<Cursor>(value->cursor);
                    break;
                case CORONA_RESET_INPUT: out.reset_input = true; break;
                case CORONA_REQUEST_CLOSE: out.close = true; break;
                default: return ABI_INVALID_ARGUMENT;
            }
            self.windows.feedback.push_back(out);
            return ABI_OK;
        });
    }
    static abi_status ABI_CALL closed(void* handle, corona_window id) {
        auto* self = static_cast<Client*>(handle);
        if (!self) return ABI_INVALID_ARGUMENT;
        if (self->owner != std::this_thread::get_id()) return ABI_WRONG_THREAD;
        const auto it = self->retiring.find(decode(id));
        if (it == self->retiring.end()) return ABI_STALE_HANDLE;
        it->second.succeed();
        self->retiring.erase(it);
        return ABI_OK;
    }
};

class Presentation final : public Kernel::ISystem, private WindowObserver {
    PluginHost& host_;
    Windows windows_;
    std::list<Client> clients_;
    std::atomic<State> state_{State::idle};
    std::thread::id owner_ = std::this_thread::get_id();

    static abi_status ABI_CALL subscribe(void* host, const corona_presentation_client* api, void** handle) {
        if (!host || !api || !handle || !api->pump || !api->stop) return ABI_INVALID_ARGUMENT;
        auto& self = *static_cast<Presentation*>(host);
        if (self.owner_ != std::this_thread::get_id()) return ABI_WRONG_THREAD;
        if (!self.collecting) return ABI_NOT_READY;
        try { *handle = &self.clients_.emplace_back(self.windows_, *api, self.host_.initializing_session()); }
        catch (...) { return ABI_OUT_OF_MEMORY; }
        return ABI_OK;
    }
    void window_opened(const WindowInfo& window) override {
        if (!windows_.slots.try_emplace(window.key).second) return;
        const auto info = describe(window);
        for (auto& c : clients_) if (c.ready() && c.api.opened) c.api.opened(c.api.user, &info);
    }
    void window_changed(const WindowInfo& window) override {
        const auto info = describe(window);
        for (auto& c : clients_) if (c.ready() && c.api.changed) c.api.changed(c.api.user, &info);
    }
    bool window_input(WindowKey key, const Input& input) override {
        const auto data = encode_input(input);
        bool ok = true;
        for (auto& c : clients_) if (c.ready() && c.api.input) ok &= c.api.input(c.api.user, encode(key), &data) != 0;
        return ok;
    }
    void window_closing(WindowKey key, WindowClose& close) override {
        auto it = windows_.slots.find(key);
        if (it == windows_.slots.end()) return;
        if (it->second.owner) Client::unbind(it->second.owner, encode(key));
        windows_.slots.erase(it);
        for (auto& c : clients_) {
            if (!c.ready() || !c.api.closing) continue;
            PluginShutdownGuard guard(c.session ? c.session->name : "client", "presentation.closing");
            if (!c.api.closing(c.api.user, encode(key)))
                c.retiring.emplace(key, close.participate());
        }
    }
    void pump_windows(std::vector<WindowFeedback>& out) override {
        for (auto& c : clients_) c.pump();
        for (auto& [key, slot] : windows_.slots) {
            if (!slot.first_present) continue;
            if (auto result = slot.first_present->result()) {
                slot.first_present.reset();
                if (result->status != WindowResult::Status::Succeeded)
                    out.push_back({.window=key, .close=true});
            }
        }
        out.insert(out.end(), windows_.feedback.begin(), windows_.feedback.end());
        windows_.feedback.clear();
    }
    std::chrono::milliseconds prepare_window_wait(std::chrono::milliseconds limit,
                                                  const std::function<void()>& wake) override {
        auto ms = static_cast<uint32_t>(std::clamp<int64_t>(limit.count(), 0, UINT32_MAX));
        for (auto& c : clients_) if (c.ready()) ms = c.wait(ms, wake);
        return std::chrono::milliseconds(ms);
    }

   public:
    explicit Presentation(PluginHost& host) : host_(host) {}
    bool collecting = true;
    bool installed = false;
    bool empty() {
        clients_.remove_if([](const Client& c) { return !c.available(); });
        return clients_.empty();
    }
    corona_presentation_api api{this, subscribe, Client::wake, Client::bind,
        Client::unbind, Client::submit, Client::feedback, Client::closed};
    std::string_view get_name() const override { return "Presentation"; }
    int get_priority() const override { return 41; } // Before the native window provider.
    State get_state() const override { return state_.load(); }
    bool initialize(Kernel::ISystemContext*) override {
        if (state_ != State::idle) return false;
        state_ = State::running;
        for (auto& c : clients_) {
            if (!c.available()) continue;
            if (c.api.prepare && c.api.prepare(c.api.user) != ABI_OK) {
                if (c.session && c.session->fail_startup("presentation prepare failed")) continue;
                stop();
                return false;
            }
            c.prepared = true;
        }
        subscribe_windows();
        return true;
    }
    void start() override {
        for (auto& c : clients_) if (c.ready() && c.api.activate) c.api.activate(c.api.user);
    }
    void update() override {
        for (auto& c : clients_) if (c.prepared) c.pump();
    }
    void stop() override {
        if (state_ != State::running) return;
        state_ = State::stopping;
        unsubscribe_windows();
        windows_.slots.clear();
        for (auto i = clients_.rbegin(); i != clients_.rend(); ++i) {
            i->retire();
        }
        state_ = State::stopped;
    }
    void shutdown() override { stop(); }
    void pause() override {}
    void resume() override {}
    int get_target_fps() const override { return 0; }
    float get_actual_fps() const override { return 0; }
    float get_average_frame_time() const override { return 0; }
    float get_max_frame_time() const override { return 0; }
    uint64_t get_total_frames() const override { return 0; }
    void reset_stats() override {}
};
std::shared_ptr<Presentation> presentation;
}  // namespace

bool publish_presentation(PluginHost& host) {
    presentation = std::make_shared<Presentation>(host);
    return host.provide_service(CORONA_PRESENTATION_SERVICE, CORONA_PRESENTATION_VERSION,
                                &presentation->api, sizeof(presentation->api));
}
bool install_presentation() {
    presentation->collecting = false;
    if (presentation->empty()) return true;
    presentation->installed = register_engine_system_provider({
        .bit = kEngineSystemPresentation, .name = "Presentation",
        .create = [system = presentation] { return system; }
    });
    return presentation->installed;
}
void release_presentation() {
    if (!presentation) return;
    if (presentation->installed) {
        presentation->stop();
        unregister_engine_system_provider(kEngineSystemPresentation);
    }
    presentation.reset();
}
}  // namespace Corona::Host
