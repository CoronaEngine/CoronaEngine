#pragma once

// CEF headers
#include <include/cef_app.h>
#include <cef_browser.h>
#include <cef_jsdialog_handler.h>
#include <cef_render_handler.h>
#include <wrapper/cef_helpers.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <memory>
#include <utility>
#include <vector>

#include "horizon/core/logging.h"

namespace Corona::Html {

struct CefView;  // 前向声明

// Applies the DevTools port policy (see cef_osr_mode.h) to CEF settings. Split out of
// initialize_cef() so the policy-to-settings wiring stays unit-testable.
void apply_remote_debugging_port(CefSettings& settings);

/// CEF 是否已初始化。未初始化的进程（scene-only 测试、无 UI 宿主）不能调用任何 CEF API，
/// 包括 CefPostTask/ExecuteJavaScript；事件推送入口必须先检查它。
bool cef_runtime_initialized();

// ============================================================================
// 离屏渲染处理器
// ============================================================================

class OffscreenRenderHandler : public CefRenderHandler {
   public:
    void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
    void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                 const RectList& dirty_rects, const void* buffer,
                 int width, int height) override;
    void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                            const RectList& dirty_rects,
                            const CefAcceleratedPaintInfo& info) override;
    void OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) override;
    void OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) override;
    bool GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY, int& screenX, int& screenY) override;
    bool GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& info) override;
    void OnImeCompositionRangeChanged(CefRefPtr<CefBrowser> browser, const CefRange& range,
                                      const RectList& bounds) override;
    void SetNotify(std::function<void()> notify) { notify_ = std::move(notify); }
    void SetView(std::shared_ptr<CefView> view);

    IMPLEMENT_REFCOUNTING(OffscreenRenderHandler);

   private:
    void record_dirty_stats(PaintElementType type, const RectList& dirty_rects, int width, int height);
    void flush_dirty_stats(int width, int height);

    std::shared_ptr<CefView> view_;
    std::function<void()> notify_;

    std::uint64_t paint_frames_ = 0;
    std::uint64_t dirty_rect_total_ = 0;
    std::uint64_t zero_dirty_frames_ = 0;
    std::uint64_t full_dirty_frames_ = 0;
    std::uint64_t covered_cells_total_ = 0;
    std::uint64_t popup_paints_ = 0;
    std::array<std::uint8_t, 64 * 32> dirty_cells_{};
};

// ============================================================================
// 离屏 CEF 客户端（主要的浏览器集成类）
// ============================================================================

class OffscreenCefClient : public CefClient,
                           public CefJSDialogHandler,
                           public CefLifeSpanHandler,
                           public CefLoadHandler,
                           public CefRequestHandler,
                           public CefRenderHandler,
                           public CefDisplayHandler,
                           public CefContextMenuHandler {
   public:
    OffscreenCefClient();

    // Install on TID_UI before binding the view. The callback schedules a
    // later task so no service work re-enters CEF from one of its callbacks.
    void SetNotify(std::function<void()> notify);
    void SetView(std::shared_ptr<CefView> view);
    CefRefPtr<CefBrowser> GetBrowser();
    void RequestClose();
    bool IsClosed();
    bool WaitForClose(std::chrono::milliseconds timeout);
    void MarkBrowserCreationFailed();

    // CefClient 接口
    CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
    CefRefPtr<CefRenderHandler> GetRenderHandler() override;
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
#if defined(_WIN32)
    bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType,
                    const CefString&, const CefString&, CefRefPtr<CefJSDialogCallback>,
                    bool& suppress) override;
    void OnResetDialogState(CefRefPtr<CefBrowser>) override;
    void OnDialogClosed(CefRefPtr<CefBrowser>) override;
#endif
    bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser> browser, const CefString& message,
                              bool is_reload, CefRefPtr<CefJSDialogCallback> callback) override;
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
    CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }

    // CefRequestHandler
    bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser,
                        CefRefPtr<CefFrame> frame,
                        CefRefPtr<CefRequest> request,
                        bool user_gesture,
                        bool is_redirect) override;

    // CefRenderHandler
    void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
    void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                 const RectList& dirtyRects, const void* buffer,
                 int width, int height) override;
    void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
                            const RectList& dirtyRects,
                            const CefAcceleratedPaintInfo& info) override;
    void OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) override;
    void OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) override;

    // CefDisplayHandler
    bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t,
                        const CefCursorInfo&) override;
    bool OnConsoleMessage(CefRefPtr<CefBrowser> browser,
                          cef_log_severity_t level,
                          const CefString& message,
                          const CefString& source,
                          int line) override;

    // CefLoadHandler
    void OnLoadEnd(CefRefPtr<CefBrowser> browser,
                   CefRefPtr<CefFrame> frame,
                   int httpStatusCode) override;
    void OnLoadError(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     ErrorCode error_code,
                     const CefString& error_text,
                     const CefString& failed_url) override;

    // CefLifeSpanHandler
    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int,
                       const CefString&, const CefString&, CefLifeSpanHandler::WindowOpenDisposition,
                       bool, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&,
                       CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override;
    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
    void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;

    void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser,
                                   TerminationStatus status,
                                   int error_code,
                                   const CefString& error_string) override;

    void OnBeforeContextMenu(CefRefPtr<CefBrowser> browser,
                             CefRefPtr<CefFrame> frame,
                             CefRefPtr<CefContextMenuParams> params,
                             CefRefPtr<CefMenuModel> model) override;

    bool OnContextMenuCommand(CefRefPtr<CefBrowser> browser,
                              CefRefPtr<CefFrame> frame,
                              CefRefPtr<CefContextMenuParams> params,
                              int command_id,
                              CefContextMenuHandler::EventFlags event_flags) override;

    void OnContextMenuDismissed(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame) override;

   private:
#if defined(_WIN32)
    void FindDialog(std::uint64_t id, std::vector<HWND> previous);
    std::uint64_t dialog_id_ = 0;
    HWND dialog_ = nullptr;
    bool finding_dialog_ = false;
#endif
    void DeferClose();
    std::function<void()> notify_;
    std::shared_ptr<CefView> view_;
    std::uint32_t view_id_ = 0;
    std::mutex browser_mutex_;
    std::condition_variable browser_closed_cv_;
    CefRefPtr<CefBrowser> browser_;
    bool close_requested_ = false;
    bool browser_closed_ = false;
    CefRefPtr<OffscreenRenderHandler> render_handler_;

    static constexpr int MENU_ID_REFRESH = 1001;

    IMPLEMENT_REFCOUNTING(OffscreenCefClient);
};

// ============================================================================
// CEF 生命周期管理
// ============================================================================

// Initialize, pump and shut down on the same CEF owner thread.
bool initialize_cef(std::function<void(int64_t)> schedule = {});
void do_cef_message_loop_work();

/**
 * @brief 关闭 CEF 框架
 */
void shutdown_cef();

}  // namespace Corona::Html
