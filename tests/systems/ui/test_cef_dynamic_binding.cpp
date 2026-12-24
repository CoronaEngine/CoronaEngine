#include <nlohmann/json.hpp>
// CEF 侧的运行时调用能力：注册函数 → 真实浏览器上下文 → 页面脚本调用 → 校验返回值与错误。
//
// 页面在 DOMContentLoaded 时调用 coronaNative，结果通过 console.log 回传；测试捕获日志。

#include <host/host_dynamic.h>
#include <services/reflection/reflection.h>
#include <host/html/cef/cef_client.h>
#include <host/html/html_host.h>
#include <host/html/html_service.h>
#include <services/events/dynamic_events.h>
#include <host/html/dynamic_bridge.h>

#include <include/cef_frame.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

class BindingTestClient final : public Corona::Html::OffscreenCefClient {
   public:
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }

    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override {
        rect = CefRect(0, 0, 64, 64);
    }

    bool OnConsoleMessage(CefRefPtr<CefBrowser> browser,
                          cef_log_severity_t level,
                          const CefString& message,
                          const CefString& source,
                          int line) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            logs_.push_back(message.ToString());
        }
        return CefDisplayHandler::OnConsoleMessage(browser, level, message, source, line);
    }

    std::vector<std::string> logs() {
        std::lock_guard<std::mutex> lock(mutex_);
        return logs_;
    }

   private:
    std::mutex mutex_;
    std::vector<std::string> logs_;
};

bool contains(const std::vector<std::string>& logs, const std::string& needle) {
    for (const auto& line : logs) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Exercise the editor API and event delivery on a real HTML view without SDL.
int test_panel_bridge() {
    using namespace Corona::Html;
    using namespace std::chrono_literals;
    install_dynamic_event_sink();
    auto service = create_html_service();
    if (!service->start()) return 1;

    ViewDesc desc;
    desc.width = desc.height = 64;
    desc.url = R"(data:text/html,<body><script>
if (typeof coronaNative['editor.pick_path'] === 'function' && !coronaNative['editor.create_panel']) {
  document.body.style.background = 'red';
  window.__coronaEmit = (name, data) => {
    if (name === 'selection' && data.id === 7) document.body.style.background = 'lime';
  };
}
</script></body>)";
    const auto view = service->create_view(desc);
    bool initial = false, broadcast = false;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!broadcast && std::chrono::steady_clock::now() < deadline) {
        service->pump();
        if (auto frame = service->take_latest_frame(view); frame && frame->valid()) {
            if (!initial && frame->bgra[2] == 255 && frame->bgra[1] == 0) {
                initial = true;
                std::thread([] {
                    Corona::Events::publish_dynamic_event("selection", R"({"id":7})");
                }).join();
            } else if (initial && frame->bgra[1] == 255 && frame->bgra[2] == 0) {
                broadcast = true;
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    service->shutdown();
    Corona::Events::set_dynamic_event_sink({});
    if (!broadcast) std::fprintf(stderr, "HTML panel bridge timed out (initial=%d)\n", int(initial));
    return broadcast ? 0 : 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (const auto exit_code = Corona::Html::initialize_for_process(argc, argv)) {
        return *exit_code;
    }
    using namespace Corona::Html;

    using namespace Corona::Reflection;
    auto& registry = runtime_registry();
    auto editor = register_editor_ui_functions(registry);
    if (!editor.ok()) {
        std::fprintf(stderr, "FAIL: editor registration: %s\n", editor.error().c_str());
        return 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--panel-bridge") return test_panel_bridge();
    if (registry.find_function("editor.create_panel")) return 1;
    constexpr const char* tools[] = {"editor.pick_path"};
    for (const auto* name : tools) {
        const auto result = registry.invoke(name, {}, {Source::Script});
        if (result.code() != ErrorCode::Exception ||
            result.error().find("CEF is not initialized") == std::string::npos) {
            std::fprintf(stderr, "FAIL: %s before UI startup: %s\n", name, result.error().c_str());
            return 1;
        }
    }
    editor.reset();
    for (const auto* name : tools) {
        if (registry.find_function(name)) {
            std::fprintf(stderr, "FAIL: %s still registered after reset\n", name);
            return 1;
        }
    }

    auto ping = Corona::Host::register_host_dynamic_functions(registry);
    const auto signature = registry.find_function("ping", {Source::Script});
    const auto string_type = registry.find_type("string", {Source::Script});
    if (!ping.ok() || !signature || !string_type || signature->params.size() != 1 ||
        signature->return_type != string_type->id || signature->params[0].type != string_type->id) {
        std::fprintf(stderr, "FAIL: host ping signature: %s\n", ping.error().c_str());
        return 1;
    }

    Registration batch;
    batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; })
        .param("a").param("b", std::int64_t{10}).expose_to_scripts();
    batch.function("makeObject", +[] { return Data::parse(R"({"ok":true,"count":3})"); })
        .expose_to_scripts();
    batch.function("readObject", +[](const Data& value) { return value.dump(); })
        .param("value").expose_to_scripts();
    batch.function("internalOnly", +[] {});
    auto fixtures = registry.commit(std::move(batch));
    if (!fixtures.ok()) {
        std::fprintf(stderr, "FAIL: test registration: %s\n", fixtures.error().c_str());
        return 1;
    }

    const std::string page = R"(data:text/html,<html><body><script>
window.addEventListener('DOMContentLoaded', () => {
  try { console.log('R:' + coronaNative.ping('hi')); } catch (e) { console.log('E:' + e); }
  try { console.log('S:' + coronaNative.sum(5)); } catch (e) { console.log('E:' + e); }
  try { console.log('J:' + coronaNative.makeObject().count); } catch (e) { console.log('E:' + e); }
  try { console.log('K:' + coronaNative.readObject({a: 7}).includes('7')); } catch (e) { console.log('E:' + e); }
  try { coronaNative.ping(); } catch (e) { console.log('MISSING:' + e); }
  try { coronaNative.sum('x'); } catch (e) { console.log('TYPE:' + e); }
  try { console.log('F:' + coronaNative.__functions().includes('ping')); } catch (e) { console.log('E:' + e); }
  console.log('DEFAULT:' + (coronaNative.sum(5, null) === 15 && coronaNative.sum(5, undefined) === 15));
  console.log('HIDDEN:' + (!coronaNative.__functions().includes('internalOnly') && !coronaNative.internalOnly));
  console.log('PLAYER:' + (!coronaNative['editor.create_panel'] && !coronaNative['editor.pick_path']));
  console.log('READY');
});
</script></body></html>)";

    if (!initialize_cef()) {
        std::fprintf(stderr, "FAIL: CEF initialization failed\n");
        return 1;
    }

    CefWindowInfo window;
#ifdef _WIN32
    window.SetAsWindowless(GetDesktopWindow());
#else
    window.SetAsWindowless(0);
#endif
    CefBrowserSettings settings;
    settings.windowless_frame_rate = 10;
    CefRefPtr<BindingTestClient> client = new BindingTestClient;
    if (!CefBrowserHost::CreateBrowser(window, client, page, settings, nullptr, nullptr)) {
        std::fprintf(stderr, "FAIL: cannot create browser\n");
        shutdown_cef();
        return 1;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline && !contains(client->logs(), "DONE")) {
        if (ping.ok() && contains(client->logs(), "READY")) {
            ping.reset();
            const auto browser = client->GetBrowser();
            const auto frame = browser ? browser->GetMainFrame() : nullptr;
            if (!frame) break;
            frame->ExecuteJavaScript(R"(
                try { coronaNative.ping('hi'); } catch (e) { console.log('REMOVED:' + e); }
                console.log('UNLISTED:' + !coronaNative.__functions().includes('ping'));
                console.log('DONE');
            )", "corona://test", 0);
        }
        do_cef_message_loop_work();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const auto logs = client->logs();
    int failures = 0;
    auto require = [&](bool condition, const char* what) {
        if (!condition) {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++failures;
        }
    };
    require(contains(logs, "R:pong: hi"), "string argument and return value");
    require(contains(logs, "S:15"), "optional argument default");
    require(contains(logs, "J:3"), "JSON object return value");
    require(contains(logs, "K:true"), "JSON object argument");
    require(contains(logs, "MISSING:"), "missing argument throws");
    require(contains(logs, "TYPE:"), "type mismatch throws");
    require(contains(logs, "F:true"), "__functions lists the registered names");
    require(contains(logs, "DEFAULT:true"), "null and undefined use defaults");
    require(contains(logs, "HIDDEN:true"), "internal functions stay hidden");
    require(contains(logs, "PLAYER:true"), "editor tools require the editor module");
    require(contains(logs, "REMOVED:"), "unregistered function throws");
    require(contains(logs, "UNLISTED:true"), "unregistered function disappears");
    require(contains(logs, "DONE"), "page finished");

    if (failures != 0) {
        std::fprintf(stderr, "--- captured logs ---\n");
        for (const auto& line : logs) {
            std::fprintf(stderr, "  %s\n", line.c_str());
        }
    }

    client->RequestClose();
    client->WaitForClose(std::chrono::seconds(5));
    client = nullptr;
    shutdown_cef();

    if (failures == 0) {
        std::printf("CefDynamicBindingTests: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}
