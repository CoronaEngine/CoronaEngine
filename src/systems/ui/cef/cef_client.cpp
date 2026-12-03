#include "cef_client.h"
#include "cef_paths.h"
#include <corona/utils/runtime_paths.h>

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
#include <system_error>
#include <thread>
#include <vector>

#include <horizon/core/logging.h>
#include <include/base/cef_callback.h>
#include <wrapper/cef_closure_task.h>

#include "browser_manager.h"
#include "cef_process.h"
#include "cef_osr_mode.h"
#include "cef_shared_texture_probe.h"

namespace Corona::Systems::UI {

namespace {

// CefShutdown is only valid after successful initialization. Our workaround for
// the bundled CEF's single-process shutdown uses the initializing thread's loop.
std::atomic<bool> g_cef_initialized{false};

bool owns_cef_message_loop() {
    return g_cef_initialized.load() && CefCurrentlyOn(TID_UI);
}

bool is_main_editor_route(const std::string& url) {
    const auto hash_pos = url.find('#');
    if (hash_pos == std::string::npos) {
        return false;
    }

    std::string route = url.substr(hash_pos + 1);
    if (const auto query_pos = route.find('?'); query_pos != std::string::npos) {
        route = route.substr(0, query_pos);
    }

    return route == "/" || route == "/MainPage";
}

bool should_preserve_alpha(BrowserTab* tab, CefRefPtr<CefBrowser> browser) {
    if (!tab) {
        return false;
    }
    if (tab->camera_view) {
        return true;
    }
    if (!tab->main_workspace) {
        return tab->transparent_overlay;
    }

    std::string url = tab->url;
    if (browser && browser->GetMainFrame()) {
        url = browser->GetMainFrame()->GetURL().ToString();
    }
    return is_main_editor_route(url);
}

}  // namespace

bool cef_runtime_initialized() {
    return g_cef_initialized.load(std::memory_order_acquire);
}

void apply_remote_debugging_port(CefSettings& settings) {
    settings.remote_debugging_port = cef_remote_debugging_port();
}

// ============================================================================
// OffscreenRenderHandler 实现
// ============================================================================

void OffscreenRenderHandler::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) {
    std::lock_guard lock(tab_mutex_);
    BrowserTab* t = tab_;
    if (t) {
        std::lock_guard geometry_lock(t->mutex);
        rect = CefRect(0, 0, t->width, t->height);
    } else {
        rect = CefRect(0, 0, 800, 600);
    }
}

void OffscreenRenderHandler::OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                                     const RectList& dirty_rects, const void* buffer,
                                     int width, int height) {
    std::lock_guard tab_lock(tab_mutex_);
    record_dirty_stats(type, dirty_rects, width, height);
    BrowserTab* t = tab_;
    if (t == nullptr) {
        return;
    }

    if (type == PET_POPUP) {
        if (buffer != nullptr && width > 0 && height > 0) {
            std::lock_guard<std::mutex> lock(t->mutex);
            t->popup.update_pixels(buffer, width, height);
            t->buffer_dirty = true;
        }
        return;
    }

    if (type == PET_VIEW && buffer && width > 0 && height > 0) {
        const bool preserve_alpha = should_preserve_alpha(t, browser);
        size_t bufferSize = static_cast<size_t>(width) * height * 4;
        std::lock_guard<std::mutex> lock(t->mutex);
        t->pixel_buffer.resize(bufferSize);
        std::memcpy(t->pixel_buffer.data(), buffer, bufferSize);

        // CEF outputs BGRA on Windows and the browser texture is declared SBGRA8_UNORM
        // (VK_FORMAT_B8G8R8A8_SRGB), so the bytes reach the GPU untouched - no channel
        // reordering here. That also keeps this buffer in the same byte order as the popup
        // overlay, which composites its pixels straight into it.
        // Alpha convention: should_preserve_alpha() decides per tab; when alpha is not part
        // of the design, force it opaque rather than letting CEF's alpha through.
        if (!preserve_alpha) {
            auto* pixels = t->pixel_buffer.data();
            for (size_t i = 3; i < bufferSize; i += 4) {
                pixels[i] = 255;
            }
        }

        t->buffer_dirty = true;
        // Remember what size this buffer actually is, so the upload path can tell whether it
        // still matches the tab's texture (see BrowserTab::paint_width).
        t->paint_width = width;
        t->paint_height = height;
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
        "[CEF/Paint] tab={} frames={} view={}x{} avg_dirty_rects={:.2f} avg_dirty_area={:.1f}% "
        "zero_dirty_frames={} full_dirty_frames={} popup_paints={}",
        tab_ != nullptr ? tab_->tab_id : -1, paint_frames_, width, height, avg_rects, avg_cover,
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
    std::lock_guard tab_lock(tab_mutex_);
    BrowserTab* t = tab_;
    if (t == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(t->mutex);
    t->popup.set_visible(show);
    t->buffer_dirty = true;
    CFW_LOG_INFO("[CEF/Popup] show={} tab={}", show, t->tab_id);
}

void OffscreenRenderHandler::OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) {
    (void)browser;
    std::lock_guard tab_lock(tab_mutex_);
    BrowserTab* t = tab_;
    if (t == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(t->mutex);
    t->popup.set_rect(rect.x, rect.y, rect.width, rect.height);
    t->buffer_dirty = true;
}

bool OffscreenRenderHandler::GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY, int& screenX, int& screenY) {
    std::lock_guard lock(tab_mutex_);
    if (!tab_) return false;

    std::lock_guard geometry_lock(tab_->mutex);
    screenX = tab_->content_screen_x + static_cast<int>(viewX * tab_->content_screen_scale);
    screenY = tab_->content_screen_y + static_cast<int>(viewY * tab_->content_screen_scale);
    return true;
}

void OffscreenRenderHandler::SetTab(BrowserTab* tab) {
    std::lock_guard lock(tab_mutex_);
    tab_ = tab;
}

bool OffscreenRenderHandler::GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) {
    std::lock_guard lock(tab_mutex_);
    if (!tab_) return false;
    std::lock_guard geometry_lock(tab_->mutex);
    // OSR buffers and popup composition currently use logical pixels. The final
    // ImGui image scales them to the host framebuffer; do not request HiDPI paint
    // buffers until the upload/resize contract also supports that resolution.
    info.device_scale_factor = 1.0f;
    info.rect = info.available_rect = CefRect(0, 0, tab_->width, tab_->height);
    return true;
}

void OffscreenRenderHandler::OnImeCompositionRangeChanged(CefRefPtr<CefBrowser>,
    const CefRange& range, const RectList& bounds) {
    std::lock_guard lock(tab_mutex_);
    if (!tab_ || bounds.empty()) return;
    std::lock_guard geometry_lock(tab_->mutex);
    tab_->ime_caret = bounds[std::min<std::size_t>(range.to, bounds.size() - 1)];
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

void OffscreenCefClient::SetTab(BrowserTab* tab) {
    tab_id_ = tab ? tab->tab_id : -1;
    if (render_handler_) {
        render_handler_->SetTab(tab);
    }
}

void OffscreenCefClient::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    CFW_LOG_INFO("CEF: OnAfterCreated tab={}, browser={}, thread={}", tab_id_,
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
        CefPostTask(TID_UI, base::BindOnce([](CefRefPtr<CefBrowser> pending_browser) {
            pending_browser->GetHost()->CloseBrowser(true);
        }, browser));
        return;
    }

    browser->GetHost()->WasHidden(false);
    browser->GetHost()->WasResized();
    browser->GetHost()->Invalidate(PET_VIEW);
}

void OffscreenCefClient::OnLoadEnd(CefRefPtr<CefBrowser> browser,
                                   CefRefPtr<CefFrame> frame,
                                   int httpStatusCode) {
    CEF_REQUIRE_UI_THREAD();
    if (!browser || !frame || !frame->IsMain()) {
        return;
    }

    CFW_LOG_INFO("CEF: OnLoadEnd tab={}, status={}, thread={}", tab_id_, httpStatusCode,
                 std::hash<std::thread::id>{}(std::this_thread::get_id()));
    browser->GetHost()->WasHidden(false);
    browser->GetHost()->WasResized();
    browser->GetHost()->Invalidate(PET_VIEW);
}

void OffscreenCefClient::OnLoadError(CefRefPtr<CefBrowser> browser,
                                    CefRefPtr<CefFrame> frame,
                                    ErrorCode error_code,
                                    const CefString& error_text,
                                    const CefString& failed_url) {
    if (error_code != ERR_ABORTED && frame && frame->IsMain()) {
        CFW_LOG_ERROR("CEF: Load failed tab={} code={} error={} URL={}",
                      tab_id_, static_cast<int>(error_code),
                      error_text.ToString(), failed_url.ToString());
    }
}

void OffscreenCefClient::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
    CEF_REQUIRE_UI_THREAD();
    if (browser) {
    }
    {
        std::lock_guard lock(browser_mutex_);
        browser_ = nullptr;
        browser_closed_ = true;
    }
    browser_closed_cv_.notify_all();
}

CefRefPtr<CefBrowser> OffscreenCefClient::GetBrowser() {
    std::lock_guard lock(browser_mutex_);
    return browser_;
}

void OffscreenCefClient::RequestClose() {
    CefRefPtr<CefBrowser> browser;
    {
        std::lock_guard lock(browser_mutex_);
        close_requested_ = true;
        browser = browser_;
    }
    if (browser) {
        browser->GetHost()->CloseBrowser(true);
    }
}

bool OffscreenCefClient::WaitForClose(std::chrono::milliseconds timeout) {
    if (owns_cef_message_loop()) {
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
    CFW_LOG_ERROR("CEF: MarkBrowserCreationFailed tab={}, thread={}", tab_id_,
                  std::hash<std::thread::id>{}(std::this_thread::get_id()));
    {
        std::lock_guard lock(browser_mutex_);
        browser_closed_ = true;
    }
    browser_closed_cv_.notify_all();
}

void OffscreenCefClient::Resize(int width, int height) {
    if (auto browser = GetBrowser()) {
        browser->GetHost()->WasResized();
        browser->GetHost()->Invalidate(PET_VIEW);
    }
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
    CFW_LOG_ERROR("CEF: Renderer terminated tab={} status={} code={} error={}",
                  tab_id_, static_cast<int>(status), error_code, error_string.ToString());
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

bool initialize_cef() {
    if (!was_cef_process_dispatch_completed()) {
        CFW_LOG_ERROR(
            "CEF process dispatch was not completed; call "
            "execute_cef_subprocess_if_needed() at the start of main()");
        return false;
    }

    // Windows takes the instance handle; POSIX takes main()'s arguments, which the
    // CEF process dispatch recorded before handing control back to the engine.
    CefMainArgs main_args = cef_main_args();
    CefRefPtr<CefApp> app = create_cef_app();

    CefSettings settings;
    // Bundled CEF 143's CefUIThread explicitly processes AtExit callbacks even
    // after Chromium disables them for the in-process renderer. This destroys
    // CefRenderManager's Mojo endpoint on the wrong sequence during shutdown.
    // The main-thread loop avoids that explicit AtExit path; it is a workaround,
    // not a requirement of single-process mode. Keep it until the bundled CEF
    // honors DisableAllAtExitManagers() in ProcessCallbacksNow().
    settings.multi_threaded_message_loop = false;
    settings.windowless_rendering_enabled = true;
    // The engine drives the loop itself (CefDoMessageLoopWork once per frame), which
    // CEF only honours when it is told the pump is external. Without it the browser
    // process runs but never delivers OnPaint on macOS.
    settings.external_message_pump = true;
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

#ifdef __APPLE__
    // CEF on macOS launches its Chromium subprocesses from a helper app bundle;
    // the main binary cannot act as its own subprocess there. The bundle layout is
    // assembled next to the executable by build_tools/cmake/corona_deploy_cef.cmake.
    const std::string helper_name = exe_path.stem().string() + " Helper";
    const auto helper_exe = exe_dir / ".." / "Frameworks" / (helper_name + ".app") /
                            "Contents" / "MacOS" / helper_name;
    set_cef_path(settings.browser_subprocess_path, helper_exe);
#else
    set_cef_path(settings.browser_subprocess_path, exe_path);
#endif
    set_cef_path(settings.resources_dir_path, exe_dir);
    set_cef_path(settings.locales_dir_path, exe_dir / "locales");
    CFW_LOG_INFO("CEF: Resource directory: {}", Utils::path_to_utf8(exe_dir));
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

    g_cef_initialized.store(true);

    CFW_LOG_INFO("CEF: single-process mode configured in C++ (main-thread message loop)");

    return true;
}

void do_cef_message_loop_work() {
    if (owns_cef_message_loop()) {
        CefDoMessageLoopWork();
    }
}

void shutdown_cef() {
    if (!g_cef_initialized.exchange(false)) {
        // CefInitialize 未成功时调用 CefShutdown() 是未定义行为（实测会挂死或崩溃）。
        CFW_LOG_INFO("CEF: shutdown skipped (CEF was not initialized successfully)");
        return;
    }
    CFW_LOG_INFO("CEF: Starting shutdown...");
    CefShutdown();
    CFW_LOG_INFO("CEF: Shutdown complete");
}

}  // namespace Corona::Systems::UI
