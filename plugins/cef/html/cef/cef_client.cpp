#include "cef_client.h"
#include "async_script_calls.h"
#include "cef_paths.h"
#include <runtime_paths.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <horizon/core/logging.h>
#include <include/base/cef_callback.h>
#include <wrapper/cef_closure_task.h>

#include "cef_view.h"
#include "cef_process.h"
#include "cef_osr_mode.h"
#include "cef_shared_texture_probe.h"
#include <presentation/ui_frame_trace.h>

namespace Corona::Html {

namespace {

std::atomic<bool> g_cef_running{false};

bool owns_external_message_loop() {
    return g_cef_running.load() && CefCurrentlyOn(TID_UI);
}

bool should_preserve_alpha(const CefView* view, CefRefPtr<CefBrowser> browser) {
    if (!view->transparent) return false;
    if (view->transparent_routes.empty()) return true;
    auto frame = browser ? browser->GetMainFrame() : nullptr;
    const std::string url = frame ? frame->GetURL().ToString() : view->url;
    const auto hash = url.find('#');
    if (hash == std::string::npos) return false;
    auto route = url.substr(hash + 1);
    route = route.substr(0, route.find('?'));
    return std::find(view->transparent_routes.begin(), view->transparent_routes.end(), route)
           != view->transparent_routes.end();
}

}  // namespace

bool cef_runtime_initialized() {
    return g_cef_running.load(std::memory_order_acquire);
}

void apply_remote_debugging_port(CefSettings& settings) {
    settings.remote_debugging_port = cef_remote_debugging_port();
}

// ============================================================================
// OffscreenRenderHandler 实现
// ============================================================================

void OffscreenRenderHandler::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) {
    auto* t = view_.get();
    if (t) {
        rect = CefRect(0, 0, t->width, t->height);
    } else {
        rect = CefRect(0, 0, 800, 600);
    }
}

void OffscreenRenderHandler::OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                     const RectList& dirty_rects, const void* buffer,
                                     int width, int height) {
    record_dirty_stats(type, dirty_rects, width, height);
    auto* t = view_.get();
    if (t == nullptr) {
        return;
    }

    if (type == PET_POPUP) {
        if (buffer != nullptr && width > 0 && height > 0) {
            t->popup.update_pixels(buffer, width, height);
            t->buffer_dirty = true;
            if (notify_) notify_();
        }
        return;
    }

    if (type == PET_VIEW && buffer && width > 0 && height > 0) {
        Diagnostics::trace_ui_frame("paint", t->id, 0, width, height);
        const bool preserve_alpha = should_preserve_alpha(t, browser);
        size_t bufferSize = static_cast<size_t>(width) * height * 4;
        t->pixel_buffer.resize(bufferSize);
        std::memcpy(t->pixel_buffer.data(), buffer, bufferSize);

        // Keep the same BGRA layout for the base paint and popup overlay.
        if (!preserve_alpha) {
            auto* pixels = t->pixel_buffer.data();
            for (size_t i = 3; i < bufferSize; i += 4) {
                pixels[i] = 255;
            }
        }

        t->buffer_dirty = true;
        t->paint_width = width;
        t->paint_height = height;
        if (notify_) notify_();
    }
}

void OffscreenRenderHandler::OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                                const RectList& dirty_rects,
                                                const CefAcceleratedPaintInfo& info) {
    (void)browser;
    (void)dirty_rects;

#if !defined(_WIN32)
    // Accelerated OSR hands the compositor a shared texture: a D3D11 handle on
    // Windows, which is the only place this build requests it. A callback here
    // means CEF took a transport the platform does not implement, so report it
    // once instead of pretending to consume the frame.
    (void)type;
    (void)info;
    static std::atomic_bool unsupported_reported{false};
    if (!unsupported_reported.exchange(true, std::memory_order_relaxed)) {
        CFW_LOG_WARNING(
            "[CEF/OSR] accelerated paints are not implemented on this platform; "
            "using the shared-memory paint path");
    }
    return;
#else
    const auto handle = reinterpret_cast<std::uintptr_t>(info.shared_texture_handle);

    if (type == PET_POPUP) {
        static std::atomic<std::uint64_t> popup_frames{0};
        const std::uint64_t popup_frame = popup_frames.fetch_add(1, std::memory_order_relaxed) + 1;
        if (popup_frame == 1 || popup_frame % 600 == 0) {
            CFW_LOG_INFO(
                "[CEF/OSR] OnAcceleratedPaint PET_POPUP frame={} handle=0x{:X} coded={}x{}"
                "（加速路径未消费弹层纹理）",
                popup_frame, handle, info.extra.coded_size.width, info.extra.coded_size.height);
        }
        return;
    }
    if (type != PET_VIEW) {
        return;
    }

    static std::atomic<std::uint64_t> frame_counter{0};
    const std::uint64_t frame = frame_counter.fetch_add(1, std::memory_order_relaxed);

    if (frame < 3 || frame % 600 == 0) {
        CFW_LOG_INFO("[CEF/OSR] OnAcceleratedPaint frame={} handle=0x{:X} coded={}x{} visible={}x{} format={}",
                     frame, handle,
                     info.extra.coded_size.width, info.extra.coded_size.height,
                     info.extra.visible_rect.width, info.extra.visible_rect.height,
                     static_cast<int>(info.format));
    }

    probe_cef_shared_texture(handle, info.extra.coded_size.width, info.extra.coded_size.height);
#endif  // _WIN32
}

void OffscreenRenderHandler::record_dirty_stats(PaintElementType type, const RectList& dirty_rects,
                                                int width, int height) {
    if (type != PET_VIEW) {
        ++popup_paints_;
        return;
    }
    if (width <= 0 || height <= 0) {
        return;
    }

    ++paint_frames_;
    dirty_rect_total_ += dirty_rects.size();
    if (dirty_rects.empty()) {
        ++zero_dirty_frames_;
    }

    constexpr int kGridWidth = 64;
    constexpr int kGridHeight = 32;
    constexpr int kGridCells = kGridWidth * kGridHeight;

    std::fill(dirty_cells_.begin(), dirty_cells_.end(), std::uint8_t{0});
    for (const auto& rect : dirty_rects) {
        const int x0 = std::clamp(rect.x, 0, width);
        const int y0 = std::clamp(rect.y, 0, height);
        const int x1 = std::clamp(rect.x + rect.width, 0, width);
        const int y1 = std::clamp(rect.y + rect.height, 0, height);
        if (x1 <= x0 || y1 <= y0) {
            continue;
        }
        const int cx0 = x0 * kGridWidth / width;
        const int cy0 = y0 * kGridHeight / height;
        const int cx1 = std::min((x1 * kGridWidth + width - 1) / width, kGridWidth - 1);
        const int cy1 = std::min((y1 * kGridHeight + height - 1) / height, kGridHeight - 1);
        for (int cy = cy0; cy <= cy1; ++cy) {
            for (int cx = cx0; cx <= cx1; ++cx) {
                dirty_cells_[static_cast<std::size_t>(cy) * kGridWidth + cx] = 1;
            }
        }
    }

    const std::uint64_t marked = static_cast<std::uint64_t>(
        std::count(dirty_cells_.begin(), dirty_cells_.end(), std::uint8_t{1}));
    covered_cells_total_ += marked;
    if (marked * 10 >= static_cast<std::uint64_t>(kGridCells) * 9) {
        ++full_dirty_frames_;
    }

    constexpr std::uint64_t kStatsIntervalFrames = 600;
    if (paint_frames_ % kStatsIntervalFrames == 0) {
        flush_dirty_stats(width, height);
    }
}

void OffscreenRenderHandler::flush_dirty_stats(int width, int height) {
    constexpr double kGridCells = 64.0 * 32.0;
    const double frames = static_cast<double>(paint_frames_);
    const double avg_rects = frames > 0.0 ? static_cast<double>(dirty_rect_total_) / frames : 0.0;
    const double avg_cover = frames > 0.0
                                 ? 100.0 * static_cast<double>(covered_cells_total_) / (frames * kGridCells)
                                 : 0.0;
    CFW_LOG_INFO(
        "[CEF/Paint] view={} frames={} view={}x{} avg_dirty_rects={:.2f} avg_dirty_area={:.1f}% "
        "zero_dirty_frames={} full_dirty_frames={} popup_paints={}",
        view_ ? view_->id.slot : 0, paint_frames_, width, height, avg_rects, avg_cover,
        zero_dirty_frames_, full_dirty_frames_, popup_paints_);

    paint_frames_ = 0;
    dirty_rect_total_ = 0;
    zero_dirty_frames_ = 0;
    full_dirty_frames_ = 0;
    covered_cells_total_ = 0;
    popup_paints_ = 0;
}

void OffscreenRenderHandler::OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) {
    (void)browser;
    auto* t = view_.get();
    if (t == nullptr) {
        return;
    }
    // A subsequent popup may have the same size. Never expose the old pixels
    // if a frame is published between OnPopupShow(true) and its first paint.
    if (show) t->popup.set_visible(true);
    else t->popup.clear();
    t->buffer_dirty = true;
    if (notify_) notify_();
    CFW_LOG_INFO("[CEF/Popup] show={} view={}", show, t->id.slot);
}

void OffscreenRenderHandler::OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) {
    (void)browser;
    auto* t = view_.get();
    if (t == nullptr) {
        return;
    }
    t->popup.set_rect(rect.x, rect.y, rect.width, rect.height);
    t->buffer_dirty = true;
    if (notify_) notify_();
}

bool OffscreenRenderHandler::GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY, int& screenX, int& screenY) {
    if (!view_) return false;

    screenX = view_->screen_x + static_cast<int>(viewX * view_->scale_x);
    screenY = view_->screen_y + static_cast<int>(viewY * view_->scale_y);
    return true;
}

void OffscreenRenderHandler::SetView(std::shared_ptr<CefView> view) {
    view_ = std::move(view);
}

bool OffscreenRenderHandler::GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) {
    if (!view_) return false;
    // Paint and compose popups in logical pixels.
    info.device_scale_factor = 1.0f;
    info.rect = info.available_rect = CefRect(0, 0, view_->width, view_->height);
    return true;
}

void OffscreenRenderHandler::OnImeCompositionRangeChanged(CefRefPtr<CefBrowser>,
    const CefRange& range, const RectList& bounds) {
    if (!view_ || bounds.empty()) return;
    const auto& caret = bounds[std::min<std::size_t>(range.to, bounds.size() - 1)];
    view_->ime_caret = {caret.x, caret.y, caret.width, caret.height};
    view_->caret_dirty = true;
    if (notify_) notify_();
}

// ============================================================================
// OffscreenCefClient 实现
// ============================================================================

OffscreenCefClient::OffscreenCefClient()
    : browser_(nullptr),
      render_handler_(new OffscreenRenderHandler()) {
}

CefRefPtr<CefRenderHandler> OffscreenCefClient::GetRenderHandler() {
    return render_handler_;
}

void OffscreenCefClient::SetNotify(std::function<void()> notify) {
    notify_ = std::move(notify);
    render_handler_->SetNotify(notify_);
}

void OffscreenCefClient::SetView(std::shared_ptr<CefView> view) {
    view_id_ = view ? view->id.slot : 0;
    view_ = std::move(view);
    render_handler_->SetView(view_);
}

bool OffscreenCefClient::OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type,
                                        const CefCursorInfo&) {
    if (!view_) return false;
    using WindowInput::Cursor;
    Cursor next = Cursor::Default;
    switch (type) {
        case CT_IBEAM: next = Cursor::Text; break;
        case CT_HAND: next = Cursor::Link; break;
        case CT_MOVE: next = Cursor::Move; break;
        case CT_CROSS: next = Cursor::Crosshair; break;
        case CT_WAIT: next = Cursor::Wait; break;
        case CT_EASTWESTRESIZE: case CT_COLUMNRESIZE: next = Cursor::ResizeEW; break;
        case CT_NORTHSOUTHRESIZE: case CT_ROWRESIZE: next = Cursor::ResizeNS; break;
        case CT_NONE: next = Cursor::Hidden; break;
        default: break;
    }
    if (view_->cursor != next) {
        view_->cursor = next;
        view_->cursor_dirty = true;
        if (notify_) notify_();
    }
    return true;
}

bool OffscreenCefClient::OnBeforePopup(
    CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&,
    CefLifeSpanHandler::WindowOpenDisposition, bool, const CefPopupFeatures&, CefWindowInfo&,
    CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) {
    // window.open would reuse this client's close state for a second, untracked
    // browser. Additional views must be created explicitly. PET_POPUP paints
    // (e.g. a select dropdown) are part of the same browser and remain enabled.
    return true;
}

void OffscreenCefClient::DeferClose() {
    // Re-read the browser after unwinding the CEF callback. A concurrent close
    // may have completed by then, so don't retain a browser past OnBeforeClose.
    auto close = CefCreateClosureTask(
        base::BindOnce(&OffscreenCefClient::RequestClose, CefRefPtr<OffscreenCefClient>(this)));
    if (!CefPostTask(TID_UI, close) && !CefPostDelayedTask(TID_UI, close, 1)) {
        CFW_LOG_ERROR("CEF: failed to schedule close for view={}", view_id_);
    }
}

void OffscreenCefClient::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    CFW_LOG_INFO("CEF: OnAfterCreated view={}, browser={}, thread={}", view_id_,
                 browser ? browser->GetIdentifier() : -1,
                 std::hash<std::thread::id>{}(std::this_thread::get_id()));

    bool close_requested = false;
    {
        std::lock_guard lock(browser_mutex_);
        if (!browser_) {
            browser_ = browser;
        }
        close_requested = close_requested_;
    }

    if (close_requested) {
        // Creation has not unwound yet. Closing synchronously here can destroy
        // the browser while CEF is still finishing its creation callback.
        DeferClose();
    } else {
        browser->GetHost()->WasHidden(view_ && !view_->visible);
        browser->GetHost()->WasResized();
        browser->GetHost()->Invalidate(PET_VIEW);
    }
    if (notify_) notify_();
}

void OffscreenCefClient::OnLoadEnd(CefRefPtr<CefBrowser> browser,
                                   CefRefPtr<CefFrame> frame,
                                   int httpStatusCode) {
    CEF_REQUIRE_UI_THREAD();
    if (!browser || !frame || !frame->IsMain()) {
        return;
    }

    CFW_LOG_INFO("CEF: OnLoadEnd view={}, status={}, thread={}", view_id_, httpStatusCode,
                 std::hash<std::thread::id>{}(std::this_thread::get_id()));
    browser->GetHost()->WasHidden(view_ && !view_->visible);
    browser->GetHost()->WasResized();
    browser->GetHost()->Invalidate(PET_VIEW);
}

void OffscreenCefClient::OnLoadError(CefRefPtr<CefBrowser> browser,
                                    CefRefPtr<CefFrame> frame,
                                    ErrorCode error_code,
                                    const CefString& error_text,
                                    const CefString& failed_url) {
    if (error_code != ERR_ABORTED && frame && frame->IsMain()) {
        CFW_LOG_ERROR("CEF: Load failed view={} code={} error={} URL={}",
                      view_id_, static_cast<int>(error_code),
                      error_text.ToString(), failed_url.ToString());
    }
}

void OffscreenCefClient::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    CFW_LOG_INFO("CEF: OnBeforeClose view={}", view_id_);
    {
        std::lock_guard lock(browser_mutex_);
        browser_ = nullptr;
        browser_closed_ = true;
    }
    browser_closed_cv_.notify_all();
    if (notify_) notify_();
    SetNotify({});
}

CefRefPtr<CefBrowser> OffscreenCefClient::GetBrowser() {
    std::lock_guard lock(browser_mutex_);
    return browser_;
}

#if defined(_WIN32)
namespace {
// Windowless views have no owner HWND. Only inspect visible Chromium widgets
// on the CEF thread, excluding windows already open for other views.
bool is_chromium_widget(HWND window) {
    wchar_t name[64]{};
    return IsWindowVisible(window) && GetClassNameW(window, name, 64) &&
           std::wstring_view(name) == L"Chrome_WidgetWin_1";
}

std::vector<HWND> chromium_windows() {
    std::vector<HWND> windows;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM data) -> BOOL {
        if (is_chromium_widget(window)) {
            reinterpret_cast<std::vector<HWND>*>(data)->push_back(window);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&windows));
    return windows;
}
}  // namespace

bool OffscreenCefClient::OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType,
                                    const CefString&, const CefString&,
                                    CefRefPtr<CefJSDialogCallback>, bool& suppress) {
    CEF_REQUIRE_UI_THREAD();
    // Native dialogs can disappear without a reset notification on windowless views.
    if (dialog_ && (GetWindowThreadProcessId(dialog_, nullptr) != GetCurrentThreadId() ||
                    !is_chromium_widget(dialog_))) {
        dialog_ = nullptr;
    }
    {
        std::lock_guard lock(browser_mutex_);
        if (close_requested_ || finding_dialog_ || dialog_) {
            suppress = true;
            return false;
        }
    }
    // CEF creates the native dialog after this callback returns.
    finding_dialog_ = CefPostTask(TID_UI, base::BindOnce(&OffscreenCefClient::FindDialog,
        CefRefPtr<OffscreenCefClient>(this), ++dialog_id_, chromium_windows()));
    return false;
}

void OffscreenCefClient::FindDialog(std::uint64_t id, std::vector<HWND> previous) {
    CEF_REQUIRE_UI_THREAD();
    if (id != dialog_id_) return;
    finding_dialog_ = false;
    for (auto window : chromium_windows()) {
        if (std::find(previous.begin(), previous.end(), window) == previous.end()) {
            dialog_ = window;
            break;
        }
    }
}

void OffscreenCefClient::OnResetDialogState(CefRefPtr<CefBrowser>) {
    CEF_REQUIRE_UI_THREAD();
    ++dialog_id_;
    finding_dialog_ = false;
    dialog_ = nullptr;
}

void OffscreenCefClient::OnDialogClosed(CefRefPtr<CefBrowser> browser) {
    OnResetDialogState(browser);
}
#endif

bool OffscreenCefClient::OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString&,
                                             bool is_reload, CefRefPtr<CefJSDialogCallback> callback) {
    CEF_REQUIRE_UI_THREAD();
    {
        std::lock_guard lock(browser_mutex_);
        // Only the host's irreversible CloseBrowser(true) path has already
        // retired the surface. Keep CEF's normal navigation/reload prompt.
        if (is_reload || !close_requested_) return false;
    }
    callback->Continue(true, CefString());
    return true;
}

void OffscreenCefClient::RequestClose() {
    CefRefPtr<CefBrowser> browser;
    {
        std::lock_guard lock(browser_mutex_);
        close_requested_ = true;
        browser = browser_;
    }
    if (browser) {
#if defined(_WIN32)
        if (CefCurrentlyOn(TID_UI)) {
            if (finding_dialog_) {
                DeferClose();
                return;
            }
            // Closing the OSR browser with a live modal widget can crash
            // Chromium. Cancel the prompt before retiring its WebContents.
            if (HWND dialog = std::exchange(dialog_, nullptr);
                dialog && GetWindowThreadProcessId(dialog, nullptr) == GetCurrentThreadId() &&
                is_chromium_widget(dialog)) {
                SendMessageW(dialog, WM_CLOSE, 0, 0);
                DeferClose();
                return;
            }
        }
#endif
        browser->GetHost()->CloseBrowser(true);
    }
}

bool OffscreenCefClient::IsClosed() {
    std::lock_guard lock(browser_mutex_);
    return browser_closed_;
}

bool OffscreenCefClient::WaitForClose(std::chrono::milliseconds timeout) {
    if (owns_external_message_loop()) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            {
                std::lock_guard lock(browser_mutex_);
                if (browser_closed_) {
                    return true;
                }
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            // OnBeforeClose runs on this thread. Never hold browser_mutex_ while
            // pumping: the callback needs that mutex to mark the browser closed.
            do_cef_message_loop_work();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    std::unique_lock lock(browser_mutex_);
    return browser_closed_cv_.wait_for(lock, timeout, [this] {
        return browser_closed_;
    });
}

void OffscreenCefClient::MarkBrowserCreationFailed() {
    CFW_LOG_ERROR("CEF: MarkBrowserCreationFailed view={}, thread={}", view_id_,
                  std::hash<std::thread::id>{}(std::this_thread::get_id()));
    {
        std::lock_guard lock(browser_mutex_);
        browser_closed_ = true;
    }
    browser_closed_cv_.notify_all();
    if (notify_) notify_();
    SetNotify({});
}

bool OffscreenCefClient::OnBeforeBrowse(CefRefPtr<CefBrowser> browser,
                                        CefRefPtr<CefFrame> frame,
                                        CefRefPtr<CefRequest> request,
                                        bool user_gesture,
                                        bool is_redirect) {
    CEF_REQUIRE_UI_THREAD();
    return false;
}

void OffscreenCefClient::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) {
    if (render_handler_) {
        render_handler_->GetViewRect(browser, rect);
    }
}

void OffscreenCefClient::OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                 const RectList& dirtyRects, const void* buffer,
                                 int width, int height) {
    if (render_handler_) {
        render_handler_->OnPaint(browser, type, dirtyRects, buffer, width, height);
    }
}

void OffscreenCefClient::OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                            const RectList& dirtyRects,
                                            const CefAcceleratedPaintInfo& info) {
    if (render_handler_) {
        render_handler_->OnAcceleratedPaint(browser, type, dirtyRects, info);
    }
}

void OffscreenCefClient::OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) {
    if (render_handler_) {
        render_handler_->OnPopupShow(browser, show);
    }
}

void OffscreenCefClient::OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) {
    if (render_handler_) {
        render_handler_->OnPopupSize(browser, rect);
    }
}

bool OffscreenCefClient::OnConsoleMessage(CefRefPtr<CefBrowser> browser,
                                          cef_log_severity_t level,
                                          const CefString& message,
                                          const CefString& source,
                                          int line) {
    const char* levelStr = "LOG";
    switch (level) {
        case LOGSEVERITY_DEBUG:
            levelStr = "DEBUG";
            break;
        case LOGSEVERITY_INFO:
            levelStr = "INFO";
            break;
        case LOGSEVERITY_WARNING:
            levelStr = "WARNING";
            break;
        case LOGSEVERITY_ERROR:
            levelStr = "ERROR";
            break;
        default:
            break;
    }

    const auto msg = message.ToString();
    if (level == LOGSEVERITY_ERROR) {
        VUE_LOG_INFO("[{}] {}", levelStr, msg.c_str());
    }
    return true;
}

void OffscreenCefClient::OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser,
                                                   TerminationStatus status,
                                                   int error_code,
                                                   const CefString& error_string) {
    CEF_REQUIRE_UI_THREAD();
    CFW_LOG_ERROR("CEF: Renderer terminated view={} status={} code={} error={}",
                  view_id_, static_cast<int>(status), error_code, error_string.ToString());
    DeferClose();
}

// ============================================================================
// CefContextMenuHandler 实现
// ============================================================================

void OffscreenCefClient::OnBeforeContextMenu(CefRefPtr<CefBrowser> browser,
                                             CefRefPtr<CefFrame> frame,
                                             CefRefPtr<CefContextMenuParams> params,
                                             CefRefPtr<CefMenuModel> model) {
    CEF_REQUIRE_UI_THREAD();

    if (!model || !frame) {
        return;
    }

    // 清空现有菜单项（可选，如果只想保留自定义菜单）
    model->Clear();

    // 添加刷新菜单项
    model->AddItem(MENU_ID_REFRESH, "刷新页面");
}

bool OffscreenCefClient::OnContextMenuCommand(CefRefPtr<CefBrowser> browser,
                                              CefRefPtr<CefFrame> frame,
                                              CefRefPtr<CefContextMenuParams> params,
                                              int command_id,
                                              CefContextMenuHandler::EventFlags event_flags) {
    CEF_REQUIRE_UI_THREAD();

    if (!browser || !frame) {
        return false;
    }

    switch (command_id) {
        case MENU_ID_REFRESH:
            // 刷新当前页面
            browser->Reload();
            CFW_LOG_INFO("Browser refresh triggered via context menu");
            return true;
        default:
            return false;
    }
}

void OffscreenCefClient::OnContextMenuDismissed(CefRefPtr<CefBrowser> browser,
                                                CefRefPtr<CefFrame> frame) {
    CEF_REQUIRE_UI_THREAD();
    // 菜单关闭时的清理工作（可选）
}

// ============================================================================
// CEF 生命周期管理
// ============================================================================

namespace {

// CEF 缓存目录必须"真实可写"而不是"存在"：Chromium 会在该目录创建 profile
// 单例锁文件（ProcessSingleton），创建失败时直接中止 CefInitialize
// （日志表现为 "Lock file can not be created! Error code: 5" ->
// "ContentMainRun failed with exit code 21"）。exists() 只能说明目录可读，
// 进程以低完整性级别运行、目录属于其他用户或位于只读介质上时都会误判。
bool prepare_cef_cache_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);  // 目录已存在时返回 false 且 ec 为空
    if (ec) {
        return false;
    }
    const auto probe = dir / ".corona_cef_write_probe";
    {
        std::ofstream stream(probe, std::ios::binary | std::ios::trunc);
        if (!stream) {
            return false;
        }
        stream << "probe";
        if (!stream) {
            return false;
        }
    }
    std::filesystem::remove(probe, ec);
    return true;
}

#if defined(_WIN32)
// 读取当前进程令牌的完整性级别 RID（0x1000=Low, 0x2000=Medium, 0x3000=High）。
// 低完整性级别进程无法写入 Medium 标签的目录，是 profile 锁文件失败的典型原因。
int cef_process_integrity_rid() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return -1;
    }
    DWORD size = 0;
    ::GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size > 0 ? size : 0);
    int rid = -1;
    if (!buffer.empty() &&
        ::GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), size, &size)) {
        const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
        // PSID 是 void*，取最后一个子权威值需要先转成 SID*（可变长结构）。
        const auto* sid = static_cast<const SID*>(label->Label.Sid);
        if (sid != nullptr && sid->SubAuthorityCount > 0) {
            rid = static_cast<int>(sid->SubAuthority[sid->SubAuthorityCount - 1]);
        }
    }
    ::CloseHandle(token);
    return rid;
}

const char* cef_integrity_name(int rid) {
    switch (rid) {
        case SECURITY_MANDATORY_UNTRUSTED_RID:
            return "untrusted";
        case SECURITY_MANDATORY_LOW_RID:
            return "low";
        case SECURITY_MANDATORY_MEDIUM_RID:
            return "medium";
        case SECURITY_MANDATORY_MEDIUM_PLUS_RID:
            return "medium-plus";
        case SECURITY_MANDATORY_HIGH_RID:
            return "high";
        case SECURITY_MANDATORY_SYSTEM_RID:
            return "system";
        default:
            return "unknown";
    }
}

std::string integrity_description() {
    const int rid = cef_process_integrity_rid();
    if (rid < 0) {
        return "unknown";
    }
    char buffer[64] = {};
    std::snprintf(buffer, sizeof(buffer), "%s(0x%x)", cef_integrity_name(rid),
                  static_cast<unsigned>(rid));
    return buffer;
}

#else

// The integrity level is a Windows process-token concept. The POSIX builds have no
// equivalent, so the diagnostic simply reports that it does not apply instead of
// carrying a second token implementation.
std::string integrity_description() { return "n/a"; }

#endif  // _WIN32

// 默认记录 libcef 的 ERROR 级别日志：CefInitialize 失败的真实原因由 libcef 自己打印，
// 设为 FATAL 会把 "Lock file can not be created" 之类关键信息全部吞掉。
cef_log_severity_t cef_log_severity_from_env() {
    if (const char* raw = std::getenv("CORONA_CEF_LOG_SEVERITY"); raw != nullptr && *raw != '\0') {
        std::string value(raw);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (value == "verbose") {
            return LOGSEVERITY_VERBOSE;
        }
        if (value == "info") {
            return LOGSEVERITY_INFO;
        }
        if (value == "warning" || value == "warn") {
            return LOGSEVERITY_WARNING;
        }
        if (value == "error") {
            return LOGSEVERITY_ERROR;
        }
        if (value == "fatal" || value == "none") {
            return LOGSEVERITY_FATAL;
        }
    }
    return LOGSEVERITY_ERROR;
}

const char* cef_log_severity_name(cef_log_severity_t severity) {
    switch (severity) {
        case LOGSEVERITY_VERBOSE:
            return "verbose";
        case LOGSEVERITY_INFO:
            return "info";
        case LOGSEVERITY_WARNING:
            return "warning";
        case LOGSEVERITY_ERROR:
            return "error";
        case LOGSEVERITY_FATAL:
            return "fatal";
        default:
            return "unknown";
    }
}

}  // namespace

bool initialize_cef(SchedulePump schedule) {
    if (!was_cef_process_prepared()) {
        CFW_LOG_ERROR("CEF: prepare the browser before starting the HTML service");
        return false;
    }
    if (cef_osr_mode() == CefOsrMode::SharedTexture) {
        CFW_LOG_ERROR("CEF: CPU frames required. Set CORONA_CEF_ACCELERATED_OSR to gpu or software.");
        return false;
    }

    CefMainArgs main_args = cef_main_args();
    CefRefPtr<CefApp> app = create_cef_app(std::move(schedule));

    CefSettings settings;
    // The host owns one long-lived CEF thread. CEF 143's built-in threaded
    // loop runs process exit callbacks on its UI thread and tears down the
    // single-process renderer's Mojo endpoint on the wrong sequence.
    settings.multi_threaded_message_loop = false;
    settings.external_message_pump = true;
    settings.windowless_rendering_enabled = true;
    settings.no_sandbox = true;
    apply_remote_debugging_port(settings);
    settings.log_severity = cef_log_severity_from_env();
    settings.uncaught_exception_stack_size = 10;

    CefString(&settings.locale).FromASCII("zh-CN");

#ifdef _WIN32
    std::filesystem::path root_cache_path;
    if (const wchar_t* test_cache = _wgetenv(L"CORONA_CEF_ROOT_CACHE"); test_cache && *test_cache) {
        root_cache_path = std::filesystem::absolute(test_cache);
    } else if (const wchar_t* local_app_data = _wgetenv(L"LOCALAPPDATA")) {
        root_cache_path = std::filesystem::path(local_app_data) / "CoronaEngine" / "CEFRoot";
    } else {
        root_cache_path = std::filesystem::current_path() / "cef_root";
    }
#else
    std::filesystem::path root_cache_path = std::filesystem::current_path() / "cef_root";
#endif

    const auto exe_path = Utils::executable_path();
    if (exe_path.empty()) {
        CFW_LOG_ERROR("CEF: failed to resolve the current executable path");
        return false;
    }
    const auto exe_dir = exe_path.parent_path();

    std::filesystem::path cache_path = root_cache_path / "Default";
    bool cache_writable = prepare_cef_cache_dir(cache_path);
    if (!cache_writable) {
        // 回退目标不依赖 cwd：优先使用 exe 所在目录，避免从其他目录启动时又落到不可写位置。
        const auto local_cache_root = exe_dir / "cef_root";
        CFW_LOG_WARNING("CEF: cache path {} is not writable; falling back to {}",
                        Utils::path_to_utf8(cache_path), Utils::path_to_utf8(local_cache_root));
        root_cache_path = local_cache_root;
        cache_path = root_cache_path / "Default";
        cache_writable = prepare_cef_cache_dir(cache_path);
        if (!cache_writable) {
            CFW_LOG_ERROR(
                "CEF: no writable cache directory (tried {} and {}); process integrity={}",
                Utils::path_to_utf8(root_cache_path.parent_path() / "Default"),
                Utils::path_to_utf8(cache_path), integrity_description());
            root_cache_path.clear();
            cache_path.clear();
        }
    }
    if (!cache_path.empty()) {
        set_cef_path(settings.root_cache_path, root_cache_path);
        set_cef_path(settings.cache_path, cache_path);
    }

    auto resources = exe_dir;
#if defined(_WIN32)
    // Standalone hosts and dynamically loaded plugins both deploy resources
    // beside libcef. The process executable can live in a different directory.
    if (const auto module = GetModuleHandleW(L"libcef.dll")) {
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return false;
        path.resize(length);
        resources = std::filesystem::path(path).parent_path();
    }
#endif
    set_cef_path(settings.resources_dir_path, resources);
    set_cef_path(settings.locales_dir_path, resources / "locales");
    CFW_LOG_INFO("CEF: Resource directory: {}", Utils::path_to_utf8(resources));
    CFW_LOG_INFO("CEF: Cache directory: {}", Utils::path_to_utf8(cache_path));

    CefString(&settings.user_agent).FromASCII("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36");
    settings.background_color = CefColorSetARGB(0, 0, 0, 0);
    settings.persist_session_cookies = true;

    if (!CefInitialize(main_args, settings, app.get(), nullptr)) {
        CFW_LOG_ERROR(
            "Failed to initialize CEF (cache={}, cache_writable={}, integrity={}, log_severity={})",
            Utils::path_to_utf8(cache_path), cache_writable ? "yes" : "no",
            integrity_description(), cef_log_severity_name(settings.log_severity));
        return false;
    }

    g_cef_running.store(true);
    CFW_LOG_INFO("CEF: single-process external loop, owner is TID_UI={}", CefCurrentlyOn(TID_UI));
    return true;
}

static void pump_on_owner() {
    static thread_local bool pumping = false;
    if (pumping) return;
    pumping = true;
#if defined(_WIN32)
    // The external pump also owns Chromium's native windows on this thread.
    // Bound each batch so continuous input doesn't starve scheduled CEF tasks.
    MSG message{};
    for (int i = 0; i < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
#endif
    CefDoMessageLoopWork();
    pumping = false;
}

void do_cef_message_loop_work() {
    if (owns_external_message_loop()) pump_on_owner();
}

void shutdown_cef() {
    if (!g_cef_running.exchange(false)) {
        // CefInitialize 未成功时调用 CefShutdown() 是未定义行为（实测会挂死或崩溃）。
        CFW_LOG_INFO("CEF: shutdown skipped (CEF was not initialized successfully)");
        return;
    }
    stop_async_script_calls();
#if defined(_WIN32)
    // OnBeforeClose only acknowledges the browser side. The renderer can
    // still be using V8 and its browser while that callback returns. Keep
    // pumping on the owner with external bridge calls already disabled.
    using namespace std::chrono_literals;
    auto diagnostic = std::chrono::steady_clock::now() + 5s;
    while (!cef_renderer_idle()) {
        pump_on_owner();
        if (std::chrono::steady_clock::now() >= diagnostic) {
            CFW_LOG_WARNING("CEF: Waiting for renderer browsers and V8 contexts to be released");
            diagnostic = std::chrono::steady_clock::now() + 5s;
        }
        std::this_thread::sleep_for(1ms);
    }
    // Dispatch UI cleanup posted by the final renderer callbacks.
    pump_on_owner();
#endif
    CFW_LOG_INFO("CEF: Starting shutdown...");
    CefShutdown();
    CFW_LOG_INFO("CEF: Shutdown complete");
}

}  // namespace Corona::Html
