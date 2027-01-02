#include <html/cef/cef_client.h>
#include <html/cef/cef_process.h>

#include <atomic>
#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>

#include <include/cef_command_line.h>

namespace {

class ShutdownTestClient final : public Corona::Html::OffscreenCefClient {
   public:
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }

    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override {
        rect = CefRect(0, 0, 64, 64);
    }

    void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                   int status) override {
        OffscreenCefClient::OnLoadEnd(browser, frame, status);
        if (frame->IsMain()) {
            loaded.store(true);
        }
    }

    void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& value) override {
        title = value.ToString();
    }

    std::string title;
    std::atomic<bool> loaded{false};
};

#if defined(_WIN32)
HWND find_test_confirm() {
    HWND found = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM result) -> BOOL {
        if (!IsWindowVisible(window)) return TRUE;
        wchar_t name[64]{};
        GetClassNameW(window, name, 64);
        if (std::wstring_view(name) != L"Chrome_WidgetWin_1") return TRUE;
        *reinterpret_cast<HWND*>(result) = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

bool test_confirm(ShutdownTestClient& client) {
    using namespace std::chrono_literals;
    auto wait = [](auto ready) {
        auto until = std::chrono::steady_clock::now() + 5s;
        do {
            Corona::Html::do_cef_message_loop_work();
            if (ready()) return true;
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < until);
        return false;
    };
    auto frame = client.GetBrowser()->GetMainFrame();
    if (!wait([&] { return client.title == "ready"; })) {
        std::cerr << "CEF lifecycle: page title not ready\n";
        return false;
    }
    for (int key : {VK_ESCAPE, VK_RETURN, 0}) {
        frame->ExecuteJavaScript("document.title = confirm('test') ? 'accepted' : 'cancelled'", "", 1);
        HWND dialog = nullptr;
        if (!wait([&] { return (dialog = find_test_confirm()) != nullptr && IsWindowEnabled(dialog); })) {
            std::cerr << "CEF lifecycle: no enabled dialog for key " << key << ", title=" << client.title << '\n';
            return false;
        }
        if (!key) return true;  // RequestClose must dismiss this one without input.
        // Pump the UI while the newly visible Chromium widget becomes interactive.
        const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16;
        auto send_at = std::chrono::steady_clock::now();
        bool sent = false;
        // Chromium can publish the result before the native widget finishes closing.
        if (!wait([&] {
            if (!IsWindowVisible(dialog)) return sent &&
                client.title == (key == VK_RETURN ? "accepted" : "cancelled");
            const auto now = std::chrono::steady_clock::now();
            if (now >= send_at && find_test_confirm() == dialog && IsWindowEnabled(dialog)) {
                PostMessageW(dialog, WM_KEYDOWN, key, scan | 1);
                PostMessageW(dialog, WM_KEYUP, key, scan | 0xc0000001);
                sent = true;
                send_at = now + 750ms;
            }
            return false;
        })) {
            std::cerr << "CEF lifecycle: key " << key << ", visible=" << IsWindowVisible(dialog)
                      << ", title=" << client.title << '\n';
            return false;
        }
    }
    return false;
}
#endif

}  // namespace

// A real CEF integration test: exercises the production settings, main-thread
// pump and WaitForClose, then requires CefShutdown to return normally. Each
// invocation gets its own process/cache because CEF cannot be reinitialized.
int run_cef_lifecycle_test(bool close_before_created) {
    using namespace Corona::Html;
    if (!initialize_cef()) {
        std::cerr << "CEF lifecycle: initialization failed\n";
        return 1;
    }
    const bool actual_single = CefCommandLine::GetGlobalCommandLine()->HasSwitch("single-process");
    bool passed = actual_single && CefCurrentlyOn(TID_UI);
    if (!passed) {
        std::cerr << "CEF lifecycle: C++ single-process/main-thread policy was not applied\n";
    }

    CefWindowInfo window;
#ifdef _WIN32
    window.SetAsWindowless(GetDesktopWindow());
#else
    window.SetAsWindowless(0);
#endif
    CefBrowserSettings settings;
    settings.windowless_frame_rate = 10;
    CefRefPtr<ShutdownTestClient> clients[2] = {new ShutdownTestClient, new ShutdownTestClient};
    for (const auto& client : clients) {
        if (!CefBrowserHost::CreateBrowser(window, client,
                "data:text/html,<html><body>shutdown test<script>document.title='ready'</script></body></html>",
                settings, nullptr, nullptr)) {
            client->MarkBrowserCreationFailed();
            passed = false;
        }
    }
    if (close_before_created) {
        clients[0]->RequestClose();
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (passed && (!clients[1]->loaded.load() ||
                     (!close_before_created && !clients[0]->loaded.load())) &&
           std::chrono::steady_clock::now() < deadline) {
        do_cef_message_loop_work();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    passed = passed && clients[1]->loaded.load() &&
             (close_before_created || clients[0]->loaded.load());
    if (!passed) {
        std::cerr << "CEF lifecycle: browser loading failed\n";
    }
#if defined(_WIN32)
    if (passed && !close_before_created && !test_confirm(*clients[1])) {
        std::cerr << "CEF lifecycle: confirmation failed\n";
        passed = false;
    }
    if (cef_renderer_idle()) {
        std::cerr << "CEF lifecycle: loaded page missing from renderer tracking\n";
        passed = false;
    }
#endif
    for (const auto& client : clients) {
        client->RequestClose();
    }
    for (auto& client : clients) {
        if (!client->WaitForClose(std::chrono::seconds(5))) {
            std::cerr << "CEF lifecycle: OnBeforeClose timed out\n";
            passed = false;
        }
        client = nullptr;
    }
    std::cout << "CEF lifecycle: CefShutdown begin" << std::endl;
    shutdown_cef();
    std::cout << "CEF lifecycle: CefShutdown complete" << std::endl;
#if defined(_WIN32)
    if (find_test_confirm()) {
        std::cerr << "CEF lifecycle: confirmation survived shutdown\n";
        passed = false;
    }
    if (!cef_renderer_idle()) {
        std::cerr << "CEF lifecycle: renderer references survived shutdown\n";
        passed = false;
    }
#endif
    return passed ? 0 : 1;
}
