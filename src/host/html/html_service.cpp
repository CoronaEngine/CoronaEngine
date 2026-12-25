#include "html_service.h"
#include "html_scheduler.h"

#include "cef/async_script_calls.h"
#include "cef/cef_client.h"
#include "cef/cef_input.h"
#include "cef/cef_osr_mode.h"
#include "cef/cef_paths.h"
#include "cef/cef_view.h"
#include <diagnostics/ui_frame_trace.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <utility>

namespace Corona::Html {
namespace {

struct Endpoint {
    explicit Endpoint(ViewId id) : frames(id) {}
    CpuFrameMailbox frames;
    std::size_t queued = 0;  // Includes commands waiting for OnAfterCreated.
};

struct Close {};
struct Request {
    ViewId view;
    std::variant<ViewDesc, Command, Close> payload;
};

bool can_replace(const Command& prior, const Command& next) {
    if (std::holds_alternative<Visibility>(prior)) return std::holds_alternative<Visibility>(next);
    if (std::holds_alternative<Geometry>(prior)) return std::holds_alternative<Geometry>(next);
    auto move = [](const Command& cmd) {
        const auto* input = std::get_if<Input>(&cmd);
        return input ? std::get_if<MouseMove>(input) : nullptr;
    };
    const auto* a = move(prior);
    const auto* b = move(next);
    return a && b && !a->leave && !b->leave && a->mouse.modifiers == b->mouse.modifiers;
}

bool releases_input(const Input& input) {
    if (const auto* key = std::get_if<Key>(&input)) return !key->pressed;
    if (const auto* click = std::get_if<MouseClick>(&input)) return click->released;
    if (const auto* motion = std::get_if<MouseMove>(&input)) return motion->leave;
    if (const auto* ime = std::get_if<Composition>(&input)) return ime->utf8.empty();
    return std::holds_alternative<CaptureLost>(input);
}

// A consumer can drop a frame on any thread, even after shutdown. Only an
// exhausted view arms the signal. No service or browser is kept alive by a frame.
struct FrameSignal {
    std::weak_ptr<HtmlScheduler> scheduler;
    std::atomic<bool> blocked{false};
};

struct Snapshot final : Frame {
    std::weak_ptr<FrameSignal> signal;
    ~Snapshot() {
        if (sequence) Diagnostics::trace_ui_frame("release", view, sequence, width, height);
        if (auto s = signal.lock(); s && s->blocked.exchange(false)) {
            if (auto scheduler = s->scheduler.lock()) scheduler->wake();
        }
    }
};

struct Browser {
    std::shared_ptr<CefView> view = std::make_shared<CefView>();
    CefRefPtr<OffscreenCefClient> client = new OffscreenCefClient;
    bool created = false;
    bool closing = false;
    std::deque<Command> pending;
    std::chrono::steady_clock::time_point resize_check{};
    std::uint64_t sequence = 0;
    std::array<std::weak_ptr<const Frame>, 3> leases;
    std::shared_ptr<FrameSignal> signal;
};

class CefHtmlService;
// The V8 bridge discovers the active service on the browser UI thread.
thread_local CefHtmlService* host_bridge = nullptr;

class CefHtmlService final : public HtmlService {
   public:
    ~CefHtmlService() override { shutdown(); }

    bool start() override {
        if (!prepare()) return false;
        activate();
        return true;
    }

    bool prepare() override {
        if (started_) return true;
        // CEF permits one initialization per process, even after shutdown.
        static bool initialized_once = false;
        if (initialized_once || cef_runtime_initialized()) return false;
        auto initialize = [this] {
            if (!initialize_cef([scheduler = scheduler_](std::int64_t delay) { scheduler->schedule(delay); })) return false;
            host_bridge = this;
            return true;
        };
#if defined(_WIN32)
        host_thread_ = std::this_thread::get_id();
        if (!thread_.start(*scheduler_, initialize, [this] { pump_browser(); },
                           [this] { close_browsers(); })) return false;
#else
        if (!initialize()) return false;
#endif
        started_ = true;
        initialized_once = true;
        std::lock_guard lock(mutex_);
        accepting_ = true;
        return true;
    }

    void activate() override {
        {
            std::lock_guard lock(mutex_);
            if (!accepting_ || active_) return;
            active_ = true;
        }
        scheduler_->wake();
    }

    ViewId create_view(ViewDesc desc) override {
        if (desc.url.empty() || desc.width <= 0 || desc.height <= 0) return {};
        std::unique_lock lock(mutex_);
        if (!accepting_) return {};
        const auto slot = free_slots_.empty() ? ++next_slot_ : free_slots_.back();
        if (!free_slots_.empty()) free_slots_.pop_back();
        ViewId id{slot, ++generation_};
        endpoints_.try_emplace(id, id);
        requests_.push_back({id, std::move(desc)});
        lock.unlock();
        scheduler_->wake();
        return id;
    }

    bool post(ViewId id, Command command) override {
        const bool input_event = std::holds_alternative<Input>(command);
        if (auto* g = std::get_if<Geometry>(&command)) {
            if (g->width <= 0 || g->height <= 0 || g->scale_x <= 0 || g->scale_y <= 0) return false;
        }
        std::unique_lock lock(mutex_);
        auto endpoint = endpoints_.find(id);
        if (endpoint == endpoints_.end()) return false;
        // Never fold motion/resize across button, focus, leave or other view commands.
        auto* last = !requests_.empty() && requests_.back().view == id
                         ? std::get_if<Command>(&requests_.back().payload) : nullptr;
        if (last && can_replace(*last, command)) {
            *last = std::move(command);
        } else {
            auto& queued = endpoint->second.queued;
            if (queued >= max_pending_commands) {
                // Keep releases behind the presses they terminate, even while
                // the browser is still being created. Only a reset may exceed
                // this reserve, so a count above it implies a trailing reset.
                constexpr auto release_limit = max_pending_commands + 32;
                auto* input = std::get_if<Input>(&command);
                if (!input) return false;
                auto* focus = std::get_if<Focus>(input);
                if (focus && !focus->focused) {
                    if (queued > release_limit) return true;
                    requests_.push_back({id, Command{Input{CaptureLost{}}}});
                    ++queued;
                } else if (queued >= release_limit || !releases_input(*input)) {
                    return false;
                }
            }
            ++queued;
            requests_.push_back({id, std::move(command)});
        }
        lock.unlock();
        if (input_event) Diagnostics::trace_ui_frame("input", id);
        scheduler_->wake();
        return true;
    }

    bool close_view(ViewId id) override {
        std::unique_lock lock(mutex_);
        if (!retire(id)) return false;
        requests_.push_back({id, Close{}});
        lock.unlock();
        scheduler_->wake();
        return true;
    }

    std::vector<Event> drain_events() override {
        std::lock_guard lock(mutex_);
        return std::exchange(events_, {});
    }

    ImageSource image_source(ViewId id) override {
        std::lock_guard lock(mutex_);
        auto it = endpoints_.find(id);
        return it == endpoints_.end() ? ImageSource{} : it->second.frames.source();
    }
    CpuFrameReader acquire_frame_reader(ViewId id) override {
        std::lock_guard lock(mutex_);
        auto it = endpoints_.find(id);
        return it == endpoints_.end() ? CpuFrameReader{} : it->second.frames.acquire_reader();
    }

    std::shared_ptr<const Frame> take_latest_frame(ViewId id) override {
        std::lock_guard lock(mutex_);
        auto it = endpoints_.find(id);
        return it == endpoints_.end() ? nullptr : it->second.frames.take_unbound();
    }

    std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                           std::function<void()> notify) override {
#if defined(_WIN32)
        return host_wait_.prepare_wait(limit, std::move(notify));
#else
        return scheduler_->prepare_wait(limit, std::move(notify));
#endif
    }

    void dispatch_pending() override {
#if !defined(_WIN32)
        if (host_bridge != this || pumping_) return;
        pumping_ = true;
        dispatch();
        pumping_ = false;
#endif
    }

    void pump() override {
#if defined(_WIN32)
        // The host consumes events and frames. It must never run CEF here.
        if (std::this_thread::get_id() == host_thread_) host_wait_.begin_pump();
#else
        pump_browser();
#endif
    }

    void shutdown() override {
        if (!started_) return;
        stop_async_script_calls();
        {
            std::lock_guard lock(mutex_);
            accepting_ = false;
            for (const auto& [id, endpoint] : endpoints_) requests_.push_back({id, Close{}});
            endpoints_.clear();
        }
#if defined(_WIN32)
        host_wait_.stop();
        thread_.join();
#else
        scheduler_->stop();
        close_browsers();
#endif
        started_ = false;
    }

   private:
    void pump_browser() {
        if (host_bridge != this || pumping_) return;
        pumping_ = true;
        scheduler_->begin_pump();
        dispatch();
        do_cef_message_loop_work();
        synchronize();
        publish_dirty();
        pumping_ = false;
#if defined(_WIN32)
        if (std::exchange(output_ready_, false)) host_wait_.wake();
#endif
    }

    void close_browsers() {
        // All accepted creates and matching closes must reach CEF before
        // waiting for OnBeforeClose. No new requests can be admitted now.
        dispatch(/*drain=*/true);
        for (auto& [id, record] : browsers_) {
            while (!record.client->WaitForClose(std::chrono::seconds(5))) {
                CFW_LOG_WARNING("Waiting for HTML view {} generation {} to close", id.slot, id.generation);
            }
        }
        synchronize();
        host_bridge = nullptr;
        shutdown_cef();
    }

    void push_event(Event event) {  // Browser thread with mutex_ held.
        events_.push_back(std::move(event));
        output_ready_ = true;
    }

    // TID_UI only. Yield to Chromium between bursts of input, and never wait
    // for the host to pick up a frame or the browser to finish closing.
    static constexpr std::size_t batch_limit = 128;

    void dispatch(bool drain = false) {
        std::deque<Request> batch;
        {
            std::lock_guard lock(mutex_);
            if (!active_) {
                // A later system failed during initialize(). Retire every
                // accepted generation without starting a browser just to close
                // it. No producer or previous batch can race this decision.
                if (drain) {
                    for (const auto& request : requests_) {
                        if (std::holds_alternative<ViewDesc>(request.payload))
                            push_event({Event::Kind::Closed, request.view});
                    }
                    requests_.clear();
                }
                return;
            }
            if (drain || requests_.size() <= batch_limit) {
                batch.swap(requests_);
            } else {
                for (std::size_t i = 0; i < batch_limit; ++i) {
                    batch.push_back(std::move(requests_.front()));
                    requests_.pop_front();
                }
            }
        }
        if (!drain && batch.size() == batch_limit) scheduler_->wake();
        for (auto& [id, payload] : batch) {
            if (auto* desc = std::get_if<ViewDesc>(&payload)) {
                open(id, std::move(*desc));
                continue;
            }
            auto it = browsers_.find(id);
            if (it == browsers_.end()) continue;
            auto& record = it->second;
            if (auto* cmd = std::get_if<Command>(&payload)) {
                if (record.created && record.pending.empty()) {
                    // Deliver live input in queue order, including focus transfers
                    // between views whose slot order differs from the event order.
                    if (auto browser = record.client->GetBrowser()) apply(record, browser, *cmd);
                    consumed(id, 1);
                } else {
                    record.pending.push_back(std::move(*cmd));
                }
            } else {
                record.closing = true;
                record.pending.clear();
                record.client->RequestClose();
            }
        }
        synchronize();
    }

    void publish_dirty() {
        for (auto& [id, record] : browsers_) {
            if (record.created && !record.closing) publish(record);
        }
    }

   public:
    std::vector<CefRefPtr<CefBrowser>> browsers() {
        std::vector<CefRefPtr<CefBrowser>> result;
        for (auto& [id, record] : browsers_) {
            if (!record.closing) {
                if (auto browser = record.client->GetBrowser()) result.push_back(browser);
            }
        }
        return result;
    }

   private:
    void consumed(ViewId id, std::size_t count) {
        std::lock_guard lock(mutex_);
        auto it = endpoints_.find(id);
        if (it != endpoints_.end()) it->second.queued -= count;
    }

    bool retire(ViewId id) {  // mutex_ held
        if (!endpoints_.erase(id)) return false;
        free_slots_.push_back(id.slot);
        return true;
    }

    void open(ViewId id, ViewDesc desc) {
        auto& record = browsers_[id];
        auto& view = *record.view;
        view.id = id;
        view.url = local_path_to_url(desc.url);
        if (!desc.route.empty()) {
            view.url = view.url.substr(0, view.url.find('#')) + "#" +
                       desc.route.substr(desc.route.starts_with('#') ? 1 : 0);
        }
        view.width = desc.width;
        view.height = desc.height;
        view.transparent = desc.transparent;
        view.transparent_routes = std::move(desc.transparent_routes);
        record.signal = std::make_shared<FrameSignal>();
        record.signal->scheduler = scheduler_;
        record.client->SetNotify([weak = std::weak_ptr(scheduler_)] {
            if (auto scheduler = weak.lock()) scheduler->wake();
        });
        record.client->SetView(record.view);

        CefWindowInfo window;
#if defined(_WIN32)
        window.SetAsWindowless(desc.parent_window ? reinterpret_cast<HWND>(desc.parent_window)
                                                 : GetDesktopWindow());
        window.shared_texture_enabled = false;
#else
        window.SetAsWindowless(0);
#endif
        CefBrowserSettings settings;
        settings.windowless_frame_rate = resolve_windowless_frame_rate();
        settings.javascript = STATE_ENABLED;
        settings.local_storage = STATE_ENABLED;
        settings.webgl = STATE_ENABLED;
        settings.background_color = CefColorSetARGB(view.transparent ? 0 : 255, 16, 19, 16);
        if (!CefBrowserHost::CreateBrowser(window, record.client, view.url, settings, nullptr, nullptr)) {
            record.client->MarkBrowserCreationFailed();
            browsers_.erase(id);
            std::lock_guard lock(mutex_);
            retire(id);
            push_event({Event::Kind::Failed, id});
        }
    }

    static void apply(Browser& record, CefRefPtr<CefBrowser> browser, const Command& cmd) {
        auto& view = *record.view;
        auto host = browser->GetHost();
        if (const auto* g = std::get_if<Geometry>(&cmd)) {
            const bool resized = view.width != g->width || view.height != g->height;
            view.width = g->width;
            view.height = g->height;
            view.screen_x = g->screen_x;
            view.screen_y = g->screen_y;
            view.scale_x = g->scale_x;
            view.scale_y = g->scale_y;
            host->NotifyScreenInfoChanged();
            if (resized) {
                // A burst of WasResized calls can finish with a paint for the
                // previous extent. Recheck once after the burst settles, even
                // if all leases are held and there is no UI upload to retry.
                record.resize_check = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                // Popup coordinates belong to the old layout. Restore the
                // clean base while waiting for a paint at the requested size.
                if (view.popup.visible()) view.buffer_dirty = true;
                view.popup.clear();
                host->WasResized();
                host->Invalidate(PET_VIEW);
            }
        } else if (const auto* vis = std::get_if<Visibility>(&cmd)) {
            view.visible = vis->visible;
            host->WasHidden(!view.visible);
            if (view.visible) host->Invalidate(PET_VIEW);
        } else if (const auto* input = std::get_if<Input>(&cmd)) {
            dispatch_input(browser, *input, view.composing);
        } else {
            host->Invalidate(PET_VIEW);
        }
    }

    // Creation and close complete asynchronously. Never access the native UI or
    // hold the mailbox mutex while invoking a CEF host or pumping its callbacks.
    void synchronize() {
        for (auto it = browsers_.begin(); it != browsers_.end();) {
            auto& [id, record] = *it;
            if (record.client->IsClosed()) {
                {
                    std::lock_guard lock(mutex_);
                    retire(id);
                    push_event({Event::Kind::Closed, id});
                }
                it = browsers_.erase(it);
                continue;
            }
            ++it;
            if (record.closing) continue;
            auto browser = record.client->GetBrowser();
            if (!browser) continue;
            if (!record.created) {
                record.created = true;
                std::lock_guard lock(mutex_);
                if (endpoints_.contains(id)) push_event({Event::Kind::Created, id});
            }
            if (!record.pending.empty()) {
                const auto count = std::min(batch_limit, record.pending.size());
                for (std::size_t i = 0; i < count; ++i) {
                    apply(record, browser, record.pending.front());
                    record.pending.pop_front();
                }
                consumed(id, count);
                if (!record.pending.empty()) scheduler_->wake();
            }
        }
    }

    void publish(Browser& record) {
        auto& view = *record.view;
        if (view.visible && record.resize_check != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() >= record.resize_check) {
            record.resize_check = {};
            if (view.paint_width != view.width || view.paint_height != view.height) {
                if (auto browser = record.client->GetBrowser()) {
                    Diagnostics::trace_ui_frame("resize_retry", view.id, 0, view.width, view.height);
                    browser->GetHost()->WasResized();
                    browser->GetHost()->Invalidate(PET_VIEW);
                }
            }
        }
        if (view.cursor_dirty) {
            view.cursor_dirty = false;
            std::lock_guard lock(mutex_);
            if (endpoints_.contains(view.id))
                push_event({Event::Kind::CursorChanged, view.id, {}, view.cursor});
        }
        if (view.caret_dirty) {
            view.caret_dirty = false;
            std::lock_guard lock(mutex_);
            if (endpoints_.contains(view.id))
                push_event({Event::Kind::CaretChanged, view.id, view.ime_caret});
        }
        if (!view.visible || !view.buffer_dirty) return;
        auto& leases = record.leases;
        const auto vacant = [](const auto& f) { return f.expired(); };
        auto slot = std::find_if(leases.begin(), leases.end(), vacant);
        if (slot == leases.end()) {
            // With two consumer leases, reclaim the unconsumed third image.
            // With three consumer leases, arm *before* rechecking availability:
            // a concurrent release then either wakes us or is already visible.
            std::lock_guard lock(mutex_);
            auto it = endpoints_.find(view.id);
            if (it == endpoints_.end()) return;
            it->second.frames.discard_latest();
            if (record.signal) record.signal->blocked.exchange(true);
            slot = std::find_if(leases.begin(), leases.end(), vacant);
            if (slot == leases.end()) return;
        }
        if (record.signal) record.signal->blocked = false;
        auto frame = std::make_shared<Snapshot>();
        frame->signal = record.signal;
        frame->view = view.id;
        frame->width = view.paint_width;
        frame->height = view.paint_height;
        if (!compose_pending_popup_frame(view.pixel_buffer, frame->width, frame->height,
                                         view.popup, view.buffer_dirty, frame->bgra)) return;
        frame->sequence = ++record.sequence;
        *slot = frame;
        std::lock_guard lock(mutex_);
        auto it = endpoints_.find(view.id);
        if (it == endpoints_.end()) return;
        Diagnostics::trace_ui_frame("publish", frame->view, frame->sequence, frame->width, frame->height);
        if (it->second.frames.publish(std::move(frame))) output_ready_ = true;
    }

    // The host controls start/stop. Browser state belongs exclusively to TID_UI.
    bool started_ = false;
    bool pumping_ = false;
    bool output_ready_ = false;
    const std::shared_ptr<HtmlScheduler> scheduler_ = std::make_shared<HtmlScheduler>();
#if defined(_WIN32)
    std::thread::id host_thread_;
    HtmlScheduler host_wait_;
    HtmlThread thread_;
#endif
    std::map<ViewId, Browser> browsers_;

    // Public endpoints never expose a browser, callback or mutable paint buffer.
    std::mutex mutex_;
    bool accepting_ = false;
    bool active_ = false;
    std::uint32_t next_slot_ = 0;
    std::uint64_t generation_ = 0;
    std::vector<std::uint32_t> free_slots_;
    std::map<ViewId, Endpoint> endpoints_;
    std::deque<Request> requests_;
    std::vector<Event> events_;
};
}  // namespace

std::shared_ptr<HtmlService> create_html_service() {
    return std::make_shared<CefHtmlService>();
}

std::vector<CefRefPtr<CefBrowser>> live_browsers() {
    if (host_bridge) return host_bridge->browsers();
    return {};
}

}  // namespace Corona::Html
