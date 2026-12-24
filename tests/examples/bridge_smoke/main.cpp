// 端到端冒烟：真实浏览器 + 真实引擎 + 桥接层。页面脚本调用 scene.create / actor.create /
// actor.info，控制台回传结果；宿主同时驱动 CEF 消息循环和引擎 tick。
//
// 这不是 ctest 用例：它启动 CEF 和引擎，耗时以秒计，适合手动或发布前跑一遍。

#include <CoronaEngine.h>
#include <host/html/cef/cef_client.h>
#include <host/html/html_host.h>
#include <host/scene_bridge/scene_bridge.h>
#include <host/html/dynamic_bridge.h>
#include "../../html_test_page.h"

#include <include/cef_command_line.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

class SmokeClient final : public Corona::Html::OffscreenCefClient {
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

bool has(const std::vector<std::string>& logs, const std::string& needle) {
    for (const auto& line : logs) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

const std::string kPage = html_test_page(R"(<html><body><script>
window.addEventListener('DOMContentLoaded', () => {
  try {
    const scene = coronaNative['scene.create']('smoke');
    const actor = coronaNative['actor.create'](scene, {
      name: 'box',
      transform: { position: [1, 2, 3] }
    });
    const info = coronaNative['actor.info'](scene, actor);
    console.log('INFO:' + info.name + '|' + info.transform.position.join(','));
    console.log('SCENES:' + coronaNative['scene.list']().length);
    console.log('ASSETS:' + JSON.stringify(coronaNative['scene.assets'](scene)));
  } catch (e) {
    console.log('ERROR:' + e);
  }
  console.log('DONE');
});
</script></body></html>)");

}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Sdk;

    if (const auto exit_code = Corona::Html::initialize_for_process(argc, argv)) {
        return *exit_code;
    }

    Corona::Sdk::Bridge::register_scene_bridge();

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;
    desc.tick_rate = 60;
    if (Engine::instance().initialize(desc) != Status::Ok) {
        std::fprintf(stderr, "FAIL: engine initialize\n");
        return 1;
    }

    Corona::Html::configure_page_bridge(kPage, {"scene.create", "actor.create", "actor.info",
                                               "scene.list", "scene.assets"});
    if (!Corona::Html::initialize_cef()) {
        std::fprintf(stderr, "FAIL: CEF initialize\n");
        Engine::instance().shutdown();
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
    CefRefPtr<SmokeClient> client = new SmokeClient;
    if (!CefBrowserHost::CreateBrowser(window, client, kPage, settings, nullptr, nullptr)) {
        std::fprintf(stderr, "FAIL: browser creation\n");
        Corona::Html::shutdown_cef();
        Engine::instance().shutdown();
        return 1;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline && !has(client->logs(), "DONE")) {
        Corona::Html::do_cef_message_loop_work();
        Engine::instance().tick(1.0 / 60.0);
    }

    const auto logs = client->logs();
    bool ok = !has(logs, "ERROR:");
    ok = ok && has(logs, "INFO:box|1,2,3");
    ok = ok && has(logs, "SCENES:1");
    ok = ok && has(logs, "ASSETS:");
    ok = ok && has(logs, "DONE");

    std::printf("--- page console ---\n");
    for (const auto& line : logs) {
        std::printf("  %s\n", line.c_str());
    }
    if (!ok) {
        std::fprintf(stderr, "bridge smoke: FAILED\n");
    }

    client->RequestClose();
    client->WaitForClose(std::chrono::seconds(5));
    client = nullptr;
    Corona::Html::shutdown_cef();
    Engine::instance().shutdown();

    if (ok) {
        std::printf("bridge smoke: all checks passed\n");
    }
    return ok ? 0 : 1;
}
