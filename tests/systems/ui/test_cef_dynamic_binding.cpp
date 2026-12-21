// CEF 侧的运行时调用能力：注册函数 → 真实浏览器上下文 → 页面脚本调用 → 校验返回值与错误。
//
// 页面在 DOMContentLoaded 时调用 coronaNative，结果通过 console.log 回传；测试捕获日志。

#include <host/ui/cef/dynamic_bridge.h>
#include <host/ui/cef/cef_runtime.h>

#include <include/cef_command_line.h>

#include "cef/cef_client.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

Corona::DynamicBinding::DynamicFuncDesc ping_desc() {
    Corona::DynamicBinding::DynamicFuncDesc desc;
    desc.name = "ping";
    desc.params = {Corona::DynamicBinding::param<std::string>("message")};
    desc.callback = [](const Corona::DynamicBinding::DynamicArgs& args)
        -> Corona::DynamicBinding::DynamicValue {
        return Corona::DynamicBinding::DynamicValue{
            std::string{"pong: "} + std::get<std::string>(args[0])};
    };
    return desc;
}

Corona::DynamicBinding::DynamicFuncDesc sum_desc() {
    Corona::DynamicBinding::DynamicFuncDesc desc;
    desc.name = "sum";
    desc.params = {Corona::DynamicBinding::param<std::int64_t>("a"),
                   Corona::DynamicBinding::param<std::int64_t>("b", std::int64_t{10})};
    desc.callback = [](const Corona::DynamicBinding::DynamicArgs& args)
        -> Corona::DynamicBinding::DynamicValue {
        return Corona::DynamicBinding::DynamicValue{
            std::get<std::int64_t>(args[0]) + std::get<std::int64_t>(args[1])};
    };
    return desc;
}

Corona::DynamicBinding::DynamicFuncDesc object_desc() {
    Corona::DynamicBinding::DynamicFuncDesc desc;
    desc.name = "makeObject";
    desc.params = {};
    desc.callback = [](const Corona::DynamicBinding::DynamicArgs&)
        -> Corona::DynamicBinding::DynamicValue {
        return Corona::DynamicBinding::DynamicValue{
            Corona::DynamicBinding::JsonText{R"({"ok":true,"count":3})"}};
    };
    return desc;
}

Corona::DynamicBinding::DynamicFuncDesc echo_object_desc() {
    Corona::DynamicBinding::DynamicFuncDesc desc;
    desc.name = "readObject";
    desc.params = {Corona::DynamicBinding::param<Corona::DynamicBinding::JsonText>("value")};
    desc.callback = [](const Corona::DynamicBinding::DynamicArgs& args)
        -> Corona::DynamicBinding::DynamicValue {
        const auto* text = std::get_if<Corona::DynamicBinding::JsonText>(&args[0]);
        return Corona::DynamicBinding::DynamicValue{text != nullptr ? text->text : ""};
    };
    return desc;
}

class BindingTestClient final : public Corona::Systems::UI::OffscreenCefClient {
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

}  // namespace

int main(int argc, char* argv[]) {
    if (const auto exit_code = Corona::Systems::UI::execute_cef_subprocess_if_needed(argc, argv)) {
        return *exit_code;
    }
    using namespace Corona::Systems::UI;

    register_dynamic_function(ping_desc());
    register_dynamic_function(sum_desc());
    register_dynamic_function(object_desc());
    register_dynamic_function(echo_object_desc());

    const std::string page = R"(data:text/html,<html><body><script>
window.addEventListener('DOMContentLoaded', () => {
  try { console.log('R:' + coronaNative.ping('hi')); } catch (e) { console.log('E:' + e); }
  try { console.log('S:' + coronaNative.sum(5)); } catch (e) { console.log('E:' + e); }
  try { console.log('J:' + coronaNative.makeObject().count); } catch (e) { console.log('E:' + e); }
  try { console.log('K:' + coronaNative.readObject({a: 7}).includes('7')); } catch (e) { console.log('E:' + e); }
  try { coronaNative.ping(); } catch (e) { console.log('MISSING:' + e); }
  try { coronaNative.sum('x'); } catch (e) { console.log('TYPE:' + e); }
  try { console.log('F:' + coronaNative.__functions().includes('ping')); } catch (e) { console.log('E:' + e); }
  console.log('DONE');
});
</script></body></html>)";

    if (!initialize_cef()) {
        std::fprintf(stderr, "FAIL: CEF initialization failed\n");
        return 1;
    }

    CefWindowInfo window;
    window.SetAsWindowless(GetDesktopWindow());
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