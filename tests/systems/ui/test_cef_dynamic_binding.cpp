#include <map>
#include <host/javascript/reflection_binding.h>
#include <services/reflection/api.h>
#include <nlohmann/json.hpp>
// CEF 侧的运行时调用能力：注册函数 → 真实浏览器上下文 → 页面脚本调用 → 校验返回值与错误。
//
// 页面在 DOMContentLoaded 时调用 coronaNative，结果通过 console.log 回传；测试捕获日志。

#include "../../reflection_ping.h"
#include <services/reflection/reflection.h>
#include <host/html/cef/cef_client.h>
#include <host/html/html_host.h>
#include <host/html/html_service.h>
#include <host/html/dynamic_bridge.h>
#include "../../html_test_page.h"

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

// Exercise the page-specific editor API on a real HTML view without SDL.
int test_panel_bridge() {
    using namespace Corona::Html;
    using namespace std::chrono_literals;
    auto service = create_html_service();
    if (!service->start()) return 1;

    ViewDesc desc;
    desc.width = desc.height = 64;
    desc.url = html_test_page(R"(<body><script>
if (typeof coronaNative['test.choose_file'] === 'function' && !coronaNative['editor.pick_path'] && !coronaNative.__reflection
    && !coronaNative.__functions && !coronaNative.ping && !coronaNative.__rpcEndpoint && !window.__coronaEmit)
  document.body.style.background = 'lime';
</script></body>)");
    configure_page_bridge(desc.url, nullptr, {.file_dialog = "test.choose_file"});
    const auto view = service->create_view(desc);
    bool opened = false;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!opened && std::chrono::steady_clock::now() < deadline) {
        service->pump();
        if (auto frame = service->take_latest_frame(view); frame && frame->valid())
            opened = frame->bgra[1] == 255 && frame->bgra[2] == 0;
        std::this_thread::sleep_for(1ms);
    }
    service->shutdown();
    if (!opened) std::fprintf(stderr, "HTML panel bridge timed out\n");
    return opened ? 0 : 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (const auto exit_code = Corona::Html::initialize_for_process(argc, argv)) {
        return *exit_code;
    }
    using namespace Corona::Html;

    using namespace Corona::Reflection;
    auto& registry = runtime_registry();
    if (registry.find_function("editor.create_panel") || registry.find_function("editor.pick_path")) {
        std::fprintf(stderr, "Editor window operations leaked into the script registry\n");
        return 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--panel-bridge") return test_panel_bridge();

    auto ping = Corona::Tests::register_ping(registry);
    const auto signature = registry.find_function("ping", {Access::Api});
    const auto string_type = registry.find_type("string", {Access::Api});
    if (!ping.ok() || !signature || !string_type || signature->params.size() != 1 ||
        signature->return_type != string_type->id || signature->params[0].type != string_type->id) {
        std::fprintf(stderr, "FAIL: host ping signature: %s\n", ping.error().c_str());
        return 1;
    }

    Registration batch{Access::Api};
    batch.function("sum", +[](std::int64_t a, std::int64_t b) { return a + b; })
        .param("a").param("b", std::int64_t{10});
    using Row = std::map<std::string, int>;
    batch.function("makeObject", +[] { return Row{{"count", 3}}; });
    batch.function("readObject", +[](const Row& value) { return value.at("a"); }).param("value");
    batch.function("internalOnly", +[] {}).internal();
    batch.function("scriptOnly", +[] {});
    auto fixtures = registry.commit(std::move(batch));
    if (!fixtures.ok()) {
        std::fprintf(stderr, "FAIL: test registration: %s\n", fixtures.error().c_str());
        return 1;
    }

    const std::string page = html_test_page(R"(<html><body><script>
window.addEventListener('DOMContentLoaded', async () => {
  const reflect = coronaNative.__reflection;
  const invoke = (name, ...args) => reflect('invoke', {name, args});
  try {
    const {functions} = await reflect('describe', {});
    console.log('R:' + await invoke('ping', 'hi'));
    console.log('S:' + await invoke('sum', 5));
    console.log('J:' + (await invoke('makeObject')).count);
    console.log('K:' + (await invoke('readObject', {a: 7}) === 7));
    try { await invoke('ping'); } catch (e) { console.log('MISSING:' + e); }
    try { await invoke('sum', 'x'); } catch (e) { console.log('TYPE:' + e); }
    console.log('F:' + !!functions.ping);
    console.log('DEFAULT:' + (await reflect('invoke', {name:'sum', kwargs:{a:5}}) === 15));
    console.log('HIDDEN:' + (!functions.internalOnly && !coronaNative.internalOnly));
    console.log('PLAYER:' + (!coronaNative['editor.create_panel'] && !coronaNative['editor.pick_path']));
    console.log('LIMITED:' + (!functions.scriptOnly && !coronaNative.__rpcEndpoint));
    console.log('NO_DIRECT:' + (!coronaNative.ping && !coronaNative.sum && !coronaNative.__functions));
    const frame = document.createElement('iframe');
    frame.onload = () => {
      console.log('FRAME:' + !frame.contentWindow.coronaNative);
      console.log('READY');
    };
    document.body.appendChild(frame);
  } catch (error) {
    console.log('E:' + error);
    console.log('DONE');
  }
});
</script></body></html>)");

    configure_page_bridge(page, nullptr, {.reflection = +[] {
        Corona::Host::JavaScript::Policy policy;
        policy.globals = {"ping", "sum", "makeObject", "readObject", "internalOnly"};
        return Corona::Host::JavaScript::bind_reflection(*Corona::Reflection::api(ABI_VERSION), std::move(policy));
    }});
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
                coronaNative.__reflection('invoke', {name:'ping', args:['hi']})
                  .catch(e => console.log('REMOVED:' + e))
                  .finally(() => console.log('DONE'));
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
    require(contains(logs, "LIMITED:true"), "script visibility alone does not grant access");
    require(contains(logs, "FRAME:true"), "child frames receive no native bridge");
    require(contains(logs, "R:pong: hi"), "string argument and return value");
    require(contains(logs, "S:15"), "optional argument default");
    require(contains(logs, "J:3"), "typed map return value");
    require(contains(logs, "K:true"), "typed map argument");
    require(contains(logs, "MISSING:"), "missing argument throws");
    require(contains(logs, "TYPE:"), "type mismatch throws");
    require(contains(logs, "F:true"), "schema lists the registered names");
    require(contains(logs, "DEFAULT:true"), "omitted named arguments use defaults");
    require(contains(logs, "HIDDEN:true"), "internal functions stay hidden");
    require(contains(logs, "PLAYER:true"), "editor tools require the editor module");
    require(contains(logs, "REMOVED:"), "unregistered function throws");
    require(contains(logs, "NO_DIRECT:true"), "direct function injection is retired");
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
