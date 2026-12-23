#include <nlohmann/json.hpp>
#include "dynamic_bridge.h"

#include <services/events/dynamic_events.h>
#include <services/reflection/numbers.h>
#include <include/cef_browser.h>
#include <include/cef_dialog_handler.h>
#include <include/cef_frame.h>
#include <include/cef_task.h>
#include <include/cef_v8.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cef_process.h"
#include "cef_paths.h"
#include "cef_client.h"
#include "browser_manager.h"
#include <utils/runtime_paths.h>
#include <host/game_launch.h>

#include <horizon/core/logging.h>

namespace Corona::Systems::UI {
namespace {
using namespace Corona::Reflection;

constexpr CallContext kScript{Source::Script};

constexpr const char* kBridgeObjectName = "coronaNative";
constexpr const char* kRpcEndpoint = "__rpcEndpoint";
constexpr const char* kListFunctionName = "__functions";

/// 已经创建、尚未释放的上下文。只在 renderer 线程读写。
std::mutex g_contexts_mutex;
std::vector<CefRefPtr<CefV8Context>> g_contexts;

std::string join_names(const std::vector<std::string>& functions) {
    std::string joined;
    for (const auto& function : functions) {
        if (!joined.empty()) {
            joined += ',';
        }
        joined += function;
    }
    return joined;
}

/// 当前上下文的 JSON 全局函数；对象/数组与 Data 之间的桥。
std::optional<std::string> stringify_current(const CefRefPtr<CefV8Value>& value) {
    auto context = CefV8Context::GetCurrentContext();
    if (!context) {
        return std::nullopt;
    }
    auto json = context->GetGlobal()->GetValue("JSON");
    if (!json || !json->IsObject()) {
        return std::nullopt;
    }
    auto stringify = json->GetValue("stringify");
    if (!stringify || !stringify->IsFunction()) {
        return std::nullopt;
    }
    CefV8ValueList args{value};
    auto result = stringify->ExecuteFunction(json, args);
    if (!result || !result->IsString()) {
        return std::nullopt;
    }
    return result->GetStringValue().ToString();
}

CefRefPtr<CefV8Value> parse_json_current(const std::string& text) {
    auto context = CefV8Context::GetCurrentContext();
    if (!context) {
        return CefV8Value::CreateString(text);
    }
    auto json = context->GetGlobal()->GetValue("JSON");
    if (!json || !json->IsObject()) {
        return CefV8Value::CreateString(text);
    }
    auto parse = json->GetValue("parse");
    if (!parse || !parse->IsFunction()) {
        return CefV8Value::CreateString(text);
    }
    CefV8ValueList args{CefV8Value::CreateString(text)};
    auto result = parse->ExecuteFunction(json, args);
    if (!result) {
        return CefV8Value::CreateString(text);
    }
    return result;
}

/// V8 值 → Value。对象/数组转成 Data，其余不支持的类型返回 false。
bool from_v8(const CefRefPtr<CefV8Value>& value, Value& out) {
    if (!value) {
        return false;
    }
    if (value->IsBool()) {
        out = value->GetBoolValue();
        return true;
    }
    if (value->IsInt()) {
        out = static_cast<std::int64_t>(value->GetIntValue());
        return true;
    }
    if (value->IsUInt()) {
        out = static_cast<std::int64_t>(value->GetDoubleValue());
        return true;
    }
    if (value->IsDouble()) {
        out = value->GetDoubleValue();
        return true;
    }
    if (value->IsObject() || value->IsArray()) {
        if (auto text = stringify_current(value)) {
            auto data = Data::parse(*text, nullptr, false);
            if (data.is_discarded()) return false;
            out = std::move(data);
            return true;
        }
        return false;
    }
    if (value->IsString()) {
        out = value->GetStringValue().ToString();
        return true;
    }
    return false;
}

CefRefPtr<CefV8Value> to_v8(const Value& value) {
    if (value.is_void()) {
        return CefV8Value::CreateUndefined();
    }
    if (value.is_null()) {
        return CefV8Value::CreateNull();
    }
    if (const auto* boolean = value.get_if<bool>()) {
        return CefV8Value::CreateBool(*boolean);
    }
    if (const auto integer = Corona::Reflection::script_integer(value)) {
        if (*integer >= INT32_MIN && *integer <= INT32_MAX) {
            return CefV8Value::CreateInt(static_cast<int32_t>(*integer));
        }
        return CefV8Value::CreateDouble(static_cast<double>(*integer));
    }
    if (const auto number = Corona::Reflection::script_number(value)) {
        return CefV8Value::CreateDouble(*number);
    }
    if (const auto* json = value.get_if<Data>()) {
        return parse_json_current(json->dump());
    }
    if (const auto* text = value.get_if<std::string>()) {
        return CefV8Value::CreateString(*text);
    }
    throw std::runtime_error("unsupported script return type");
}

// Only the selected local entry page can obtain the per-launch loopback session.
// Check at invocation too: a V8 function may be passed to a different frame.
bool is_runtime_page(const CefRefPtr<CefV8Context>& context) {
    if (!context) return false;
    auto frame = context->GetFrame();
    if (!frame || !frame->IsMain()) return false;
    auto url = frame->GetURL().ToString();
    url = url.substr(0, url.find_first_of("?#"));
    const auto index = GameLaunch::frontend_index_path();
    return url == local_path_to_url(Utils::path_to_utf8(index));
}

class DynamicV8Handler final : public CefV8Handler {
   public:
    bool Execute(const CefString& name,
                 CefRefPtr<CefV8Value> object,
                 const CefV8ValueList& arguments,
                 CefRefPtr<CefV8Value>& retval,
                 CefString& exception) override {
        (void)object;

        const std::string function_name = name.ToString();
        const auto& registry = runtime_registry();

        if (function_name == kRpcEndpoint) {
            if (!is_runtime_page(CefV8Context::GetCurrentContext())) {
                exception = "UI endpoint unavailable";
                return true;
            }
            retval = CefV8Value::CreateString(GameLaunch::environment("CORONA_UI_RPC"));
            return true;
        }
        if (function_name == kListFunctionName) {
            retval = CefV8Value::CreateString(join_names(registry.names(kScript)));
            return true;
        }

        Arguments raw;
        raw.reserve(arguments.size());
        for (const auto& argument : arguments) {
            if (!argument || argument->IsUndefined() || argument->IsNull()) {
                raw.push_back(std::nullopt);
                continue;
            }
            Value value;
            if (!from_v8(argument, value)) {
                exception = CefString(
                    ("parameter " + std::to_string(raw.size()) + " has an unsupported type").c_str());
                return true;
            }
            raw.push_back(std::move(value));
        }

        try {
            const auto result = registry.invoke(function_name, raw, kScript);
            if (!result.ok()) {
                exception = CefString(result.error());
                return true;
            }
            retval = to_v8(result.value());
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[Bridge] callback failed: %s (method=%s)\n", error.what(),
                         function_name.c_str());
            std::fflush(stderr);
            exception = CefString(error.what());
            return true;
        } catch (...) {
            std::fprintf(stderr, "[Bridge] callback failed: unknown exception (method=%s)\n",
                         function_name.c_str());
            std::fflush(stderr);
            exception = CefString("unknown exception");
            return true;
        }
        return true;
    }

   private:
    IMPLEMENT_REFCOUNTING(DynamicV8Handler);
};

/// 把一个上下文与注册表同步：新增函数挂上、已注销的摘掉。
void sync_context(const CefRefPtr<CefV8Context>& context) {
    if (!context || !context->IsValid() || !context->Enter()) {
        return;
    }

    auto window = context->GetGlobal();
    auto bridge = window->GetValue(kBridgeObjectName);
    if (!bridge || !bridge->IsObject()) {
        bridge = CefV8Value::CreateObject(nullptr, nullptr);
        window->SetValue(kBridgeObjectName, bridge, V8_PROPERTY_ATTRIBUTE_NONE);
    }

    const auto functions = runtime_registry().names(kScript);

    std::set<std::string> wanted{kListFunctionName};
    wanted.insert(functions.begin(), functions.end());
    if (is_runtime_page(context)) wanted.insert(kRpcEndpoint);

    std::vector<CefString> existing;
    bridge->GetKeys(existing);
    for (const auto& key : existing) {
        if (wanted.count(key.ToString()) == 0) {
            bridge->DeleteValue(key);
        }
    }

    CefRefPtr<CefV8Handler> handler = new DynamicV8Handler();
    for (const auto& function : functions) {
        bridge->SetValue(function, CefV8Value::CreateFunction(function, handler),
                         V8_PROPERTY_ATTRIBUTE_NONE);
    }
    if (wanted.contains(kRpcEndpoint)) {
        bridge->SetValue(kRpcEndpoint, CefV8Value::CreateFunction(kRpcEndpoint, handler),
                         V8_PROPERTY_ATTRIBUTE_NONE);
    }
    bridge->SetValue(kListFunctionName, CefV8Value::CreateFunction(kListFunctionName, handler),
                     V8_PROPERTY_ATTRIBUTE_NONE);

    context->Exit();
}

void sync_all_contexts() {
    std::vector<CefRefPtr<CefV8Context>> contexts;
    {
        std::lock_guard<std::mutex> lock(g_contexts_mutex);
        contexts = g_contexts;
    }
    for (const auto& context : contexts) {
        sync_context(context);
    }
}

// 事件推送：直接取每个标签页当前的 browser 主 frame 执行 JS。OnContextCreated 里记住的
// frame 在页面重导航后会变成过期对象，ExecuteJavaScript 静默不生效——这是事件丢在
// about:blank 上的原因，所以这里每次都从 BrowserManager 取活着的 browser。
std::string quote_js(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '\\' || c == '"') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out += c;
        }
    }
    out += '"';
    return out;
}

void run_event_on_ui_thread(const std::string& name, const std::string& payload) {
    const std::string code = "window.__coronaEmit&&window.__coronaEmit(" + quote_js(name) + "," +
                             (payload.empty() ? std::string{"null"} : payload) + ");";
    std::size_t dispatched = 0;
    for (const auto& entry : BrowserManager::instance().tabs_snapshot()) {
        auto* tab = entry.tab;
        if (tab == nullptr || tab->client == nullptr) {
            continue;
        }
        const auto browser = tab->client->GetBrowser();
        if (!browser) {
            continue;
        }
        const auto frame = browser->GetMainFrame();
        if (!frame || !frame->IsValid()) {
            continue;
        }
        frame->ExecuteJavaScript(code, "corona://event", 0);
        ++dispatched;
    }
    CFW_LOG_DEBUG("[Bridge] event '{}' -> {} page(s)", name, dispatched);
}

class EventTask final : public CefTask {
   public:
    EventTask(std::string name, std::string payload)
        : name_(std::move(name)), payload_(std::move(payload)) {}

    void Execute() override { run_event_on_ui_thread(name_, payload_); }

   private:
    std::string name_;
    std::string payload_;
    IMPLEMENT_REFCOUNTING(EventTask);
};

// ---------------------------------------------------------------------------
// 文件对话框：用 CEF 自带的系统对话框。返回的绝对路径经 `editor.path` 事件回到页面；页面
// 侧不需要第二个通道，也不用在 C++ 里认识"项目"或"场景"这两个词。
// ---------------------------------------------------------------------------
std::string escape_json(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\\' || c == '"') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            continue;
        } else {
            out += c;
        }
    }
    return out;
}

class PickPathCallback final : public CefRunFileDialogCallback {
   public:
    void OnFileDialogDismissed(const std::vector<CefString>& file_paths) override {
        std::string payload = R"({"path": null})";
        if (!file_paths.empty() && !file_paths.front().empty()) {
            payload = R"({"path": ")" + escape_json(file_paths.front().ToString()) + R"("})";
        }
        // Documented to arrive on the browser UI thread already.
        run_event_on_ui_thread("editor.path", payload);
    }

   private:
    IMPLEMENT_REFCOUNTING(PickPathCallback);
};

void run_pick_path_on_ui_thread(const std::string& title, const std::string& filter_list,
                                bool folder) {
    std::vector<CefString> filters;
    if (!folder) {
        std::size_t start = 0;
        while (start <= filter_list.size()) {
            const auto comma = filter_list.find(',', start);
            const auto chunk = filter_list.substr(
                start, comma == std::string::npos ? std::string::npos : comma - start);
            if (!chunk.empty()) {
                filters.push_back(chunk);
            }
            if (comma == std::string::npos) {
                break;
            }
            start = comma + 1;
        }
    }
    for (const auto& entry : BrowserManager::instance().tabs_snapshot()) {
        auto* tab = entry.tab;
        if (tab == nullptr || tab->client == nullptr) {
            continue;
        }
        const auto browser = tab->client->GetBrowser();
        if (!browser) {
            continue;
        }
        const auto host = browser->GetHost();
        if (!host) {
            continue;
        }
        host->RunFileDialog(folder ? FILE_DIALOG_OPEN_FOLDER : FILE_DIALOG_OPEN, title,
                            CefString(), filters, new PickPathCallback());
        return;  // one dialog at a time; the first live browser is the editor
    }
    CFW_LOG_WARNING("[Bridge] editor.pick_path found no live browser");
}

class PickPathTask final : public CefTask {
   public:
    PickPathTask(std::string title, std::string filters, bool folder)
        : title_(std::move(title)), filters_(std::move(filters)), folder_(folder) {}

    void Execute() override { run_pick_path_on_ui_thread(title_, filters_, folder_); }

   private:
    std::string title_;
    std::string filters_;
    bool folder_{false};
    IMPLEMENT_REFCOUNTING(PickPathTask);
};

void pick_path(const std::string& title, const std::string& filters, bool folder) {
    if (!cef_runtime_initialized()) {
        throw std::runtime_error("editor.pick_path: CEF is not initialized");
    }
    if (CefCurrentlyOn(TID_UI)) {
        run_pick_path_on_ui_thread(title, filters, folder);
    } else {
        CefPostTask(TID_UI, new PickPathTask(title, filters, folder));
    }
}

std::string editor_panel_title(std::string_view kind) {
    if (kind == "outliner") return "场景树";
    if (kind == "camera") return "相机";
    if (kind == "audio") return "音频";
    if (kind == "assets") return "资产";
    if (kind == "actor") return "Actor";
    if (kind == "material") return "材质";
    return std::string{kind};
}

void create_editor_panel_on_ui_thread(std::string kind) {
    if (kind.empty()) return;
    auto& manager = BrowserManager::instance();
    const std::string panel_id = "corona." + kind;
    if (auto* existing = manager.find_tab_by_panel_id(panel_id)) {
        existing->native_focus_requested = true;
        return;
    }

    const auto index = GameLaunch::frontend_index_path();
    if (!std::filesystem::exists(index)) {
        CFW_LOG_WARNING("[Bridge] editor.create_panel: frontend missing at {}",
                        Utils::path_to_utf8(index));
        return;
    }

    const int tab_id = manager.create_tab(Utils::path_to_utf8(index), "/Panel/" + kind,
                                          TabKind::Panel, 420, 520, 180, 120);
    if (auto* tab = manager.get_tab(tab_id)) {
        tab->panel_id = panel_id;
        tab->panel_title = editor_panel_title(kind);
    }
}

class CreatePanelTask final : public CefTask {
   public:
    explicit CreatePanelTask(std::string kind) : kind_(std::move(kind)) {}
    void Execute() override { create_editor_panel_on_ui_thread(kind_); }

   private:
    std::string kind_;
    IMPLEMENT_REFCOUNTING(CreatePanelTask);
};

void create_editor_panel(const std::string& kind) {
    if (!cef_runtime_initialized()) {
        throw std::runtime_error("editor.create_panel: CEF is not initialized");
    }
    if (CefCurrentlyOn(TID_UI)) {
        create_editor_panel_on_ui_thread(kind);
    } else {
        CefPostTask(TID_UI, new CreatePanelTask(kind));
    }
}

class DynamicRenderProcessHandler final : public CefRenderProcessHandler {
   public:
    void OnContextCreated(CefRefPtr<CefBrowser> browser,
                          CefRefPtr<CefFrame> frame,
                          CefRefPtr<CefV8Context> context) override {
        (void)browser;
        (void)frame;  // events dispatch through the live browser main frame, not this callback
        {
            std::lock_guard<std::mutex> lock(g_contexts_mutex);
            g_contexts.push_back(context);
        }
        sync_context(context);
    }

    void OnContextReleased(CefRefPtr<CefBrowser> browser,
                           CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefV8Context> context) override {
        (void)browser;
        {
            std::lock_guard<std::mutex> lock(g_contexts_mutex);
            g_contexts.erase(std::remove_if(g_contexts.begin(), g_contexts.end(),
                                            [&](const CefRefPtr<CefV8Context>& entry) {
                                                return !entry || entry->IsSame(context);
                                            }),
                             g_contexts.end());
        }
        // Nothing to release: event dispatch reads the live browser main frame each time.
        (void)frame;
    }

   private:
    IMPLEMENT_REFCOUNTING(DynamicRenderProcessHandler);
};

}  // namespace

Reflection::RegistrationResult register_editor_ui_functions(Reflection::Registry& registry) {
    Reflection::Registration batch;
    batch.function("editor.pick_path", &pick_path)
        .param("title", std::string{})
        .param("filters", std::string{})
        .param("folder", false)
        .expose_to_scripts();
    batch.function("editor.create_panel", &create_editor_panel)
        .param("kind", std::string{})
        .expose_to_scripts();
    return registry.commit(std::move(batch));
}

void install_dynamic_event_sink() {
    Corona::Events::set_dynamic_event_sink(
        [](const std::string& name, const std::string& json_payload) {
            // 未初始化 CEF 的进程（scene-only 测试、无 UI 宿主）没有渲染进程，调用 CEF API 会直接
            // 以 "invalid version" FATAL 退出，因此事件在这里丢弃。
            if (!cef_runtime_initialized()) {
                return;
            }
            if (CefCurrentlyOn(TID_UI)) {
                run_event_on_ui_thread(name, json_payload);
                return;
            }
            CefPostTask(TID_UI, new EventTask(name, json_payload));
        });
}

void refresh_dynamic_functions_now() {
    sync_all_contexts();
}

CefRefPtr<CefRenderProcessHandler> create_cef_render_process_handler() {
    return new DynamicRenderProcessHandler();
}

}  // namespace Corona::Systems::UI
