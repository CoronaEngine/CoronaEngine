#include <nlohmann/json.hpp>
#include <host/html/dynamic_bridge.h>

#include <services/reflection/numbers.h>
#include <services/reflection/registry.h>
#include <include/base/cef_callback.h>
#include <include/cef_browser.h>
#include <include/cef_dialog_handler.h>
#include <include/cef_frame.h>
#include <include/cef_task.h>
#include <include/cef_v8.h>
#include <wrapper/cef_closure_task.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "async_script_calls.h"
#include "cef_process.h"
#include "cef_paths.h"
#include "cef_client.h"
#include "cef_view.h"

namespace Corona::Html {
namespace {
using namespace Corona::Reflection;

constexpr CallContext kScript{Access::Api};

constexpr const char* kBridgeObjectName = "coronaNative";
constexpr const char* kReflection = "__reflection";
constexpr const char* kRpcEndpoint = "__rpcEndpoint";
constexpr const char* kListFunctionName = "__functions";

// V8 handles stay on the renderer. The CEF UI thread only checks for
// outstanding browsers and contexts while draining a single-process shutdown.
std::mutex g_contexts_mutex;
std::vector<CefRefPtr<CefV8Context>> g_contexts;
std::size_t g_renderer_browsers = 0;

void renderer_browser_released() {
    std::lock_guard lock(g_contexts_mutex);
    --g_renderer_browsers;
}

struct ScriptData { Data value; };

// Copy structured values while the V8 context is entered. Never send V8 handles to workers.
Data script_data(const CefRefPtr<CefV8Value>& value, unsigned depth = 0) {
    if (!value || depth > 64) throw std::runtime_error("Invalid or deeply nested script value");
    if (value->IsNull()) return nullptr;
    if (value->IsString()) return value->GetStringValue().ToString();
    if (value->IsBool()) return value->GetBoolValue();
    if (value->IsInt()) return value->GetIntValue();
    if (value->IsDouble() || value->IsUInt()) return value->GetDoubleValue();
    if (value->IsArray()) {
        auto list = Data::array();
        const int length = value->GetArrayLength();
        for (int i = 0; i < length; ++i) list.push_back(script_data(value->GetValue(i), depth + 1));
        return list;
    }
    if (!value->IsObject() || value->IsFunction()) throw std::runtime_error("Invalid script value");
    std::vector<CefString> keys;
    value->GetKeys(keys);
    auto result = Data::object();
    for (const auto& key : keys) {
        auto item = value->GetValue(key);
        if (item && !item->IsUndefined()) result[key.ToString()] = script_data(item, depth + 1);
    }
    return result;
}

CefRefPtr<CefV8Value> script_value(const Data& data) {
    if (data.is_null()) return CefV8Value::CreateNull();
    if (data.is_boolean()) return CefV8Value::CreateBool(data.get<bool>());
    if (data.is_number()) return CefV8Value::CreateDouble(data.get<double>());
    if (data.is_string()) return CefV8Value::CreateString(data.get_ref<const std::string&>());
    if (data.is_array()) {
        auto list = CefV8Value::CreateArray(static_cast<int>(data.size()));
        int i = 0;
        for (const auto& item : data) list->SetValue(i++, script_value(item));
        return list;
    }
    auto obj = CefV8Value::CreateObject(nullptr, nullptr);
    for (const auto& [key, value] : data.items())
        obj->SetValue(key, script_value(value), V8_PROPERTY_ATTRIBUTE_NONE);
    return obj;
}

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

}  // namespace

CefRefPtr<CefV8Value> to_v8(const Reflection::Value& value) {
    if (auto* data = value.get_if<ScriptData>()) return script_value(data->value);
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

namespace {
struct PageBridge {
    std::string url;
    std::set<std::string> functions;
    RpcEndpoint rpc = nullptr;
    Host::PageBindings bindings;
};

std::mutex bridge_mutex;
std::shared_ptr<const PageBridge> policy;

std::shared_ptr<const PageBridge> page_bridge(const CefRefPtr<CefV8Context>& context) {
    if (!context) return {};
    auto frame = context->GetFrame();
    if (!frame || !frame->IsMain()) return {};
    auto url = frame->GetURL().ToString();
    if (url.starts_with("file:")) url = url.substr(0, url.find_first_of("?#"));
    std::lock_guard lock(bridge_mutex);
    if (!policy || policy->url.empty() || policy->url != url) return {};
    return policy;
}

std::vector<std::string> available_functions(const PageBridge& page) {
    std::vector<std::string> names;
    for (const auto& name : page.functions) {
        if (name == page.bindings.file_dialog ||
            runtime_registry().find_function(name, kScript))
            names.push_back(name);
    }
    return names;
}

void pick_path(int browser_id, std::uint64_t reply, const std::string& title,
               const std::string& filter_list, bool folder);

class DynamicV8Handler final : public CefV8Handler {
   public:
    bool Execute(const CefString& name,
                 CefRefPtr<CefV8Value> object,
                 const CefV8ValueList& arguments,
                 CefRefPtr<CefV8Value>& retval,
                 CefString& exception) override {
        (void)object;

        const std::string function_name = name.ToString();
        // A function reference can outlive a navigation or be passed to a frame.
        const auto context = CefV8Context::GetCurrentContext();
        const auto page = page_bridge(context);
        const auto caller = CefV8Context::GetEnteredContext();
        if (!page || (caller && !caller->IsSame(context))) {
            exception = "Native bridge unavailable";
            return true;
        }
        if (function_name == kRpcEndpoint && page->rpc) {
            retval = CefV8Value::CreateString(page->rpc());
            return true;
        }
        if (function_name == kListFunctionName && !page->functions.empty()) {
            retval = CefV8Value::CreateString(join_names(available_functions(*page)));
            return true;
        }
        if (function_name == kReflection && page->bindings.reflection) {
            try {
                if (arguments.size() != 2 || !arguments[0]->IsString() || !arguments[1]->IsObject())
                    throw std::runtime_error("Expected reflection operation and parameters");
                auto op = arguments[0]->GetStringValue().ToString();
                auto params = script_data(arguments[1]);
                if (factory_ != page->bindings.reflection) {
                    binding_ = std::make_shared<Host::ScriptBinding>();
                    factory_ = page->bindings.reflection;
                }
                retval = CefV8Value::CreatePromise();
                if (!retval) throw std::runtime_error("Cannot create reflection promise");
                dispatch_async_script_task([binding = binding_, create = factory_,
                                            op = std::move(op), params = std::move(params)] {
                    if (!*binding) *binding = create();
                    return CallResult(Value(ScriptData{(*binding)(op, params)}));
                }, retval);
            } catch (const std::exception& e) {
                exception = e.what();
            }
            return true;
        }
        if (!page->functions.contains(function_name)) {
            exception = "Native function unavailable";
            return true;
        }
        if (!page->bindings.file_dialog.empty() && function_name == page->bindings.file_dialog) {
            if (arguments.size() != 3 || !arguments[0]->IsString() || !arguments[1]->IsString() ||
                !arguments[2]->IsBool() || !context->GetBrowser()) {
                exception = "Expected title, filters and folder flag";
                return true;
            }
            retval = CefV8Value::CreatePromise();
            if (!retval) {
                exception = "Cannot create file dialog promise";
                return true;
            }
            const auto reply = reserve_script_reply(retval);
            if (reply) pick_path(context->GetBrowser()->GetIdentifier(), reply,
                                 arguments[0]->GetStringValue().ToString(),
                                 arguments[1]->GetStringValue().ToString(), arguments[2]->GetBoolValue());
            return true;
        }
        const auto& registry = runtime_registry();
        const auto function = registry.find_function(function_name, kScript);
        if (!function) {
            exception = "unknown function: " + function_name;
            return true;
        }
        // Only explicitly marked functions can run off the renderer. Python
        // and native callers retain the registry's synchronous contract.
        const auto policy = function->metadata.find("js.async");
        const auto* async = policy == function->metadata.end() ? nullptr : policy->second.get_if<bool>();
        CefRefPtr<CefV8Value> promise;
        if (async && *async) {
            promise = CefV8Value::CreatePromise();
            if (!promise) {
                exception = "cannot create JavaScript Promise";
                return true;
            }
            retval = promise;
        }
        auto fail = [&](const std::string& message) {
            if (promise) promise->RejectPromise(message);
            else exception = message;
        };
        try {
            Arguments raw;
            raw.reserve(arguments.size());
            for (const auto& argument : arguments) {
                if (!argument || argument->IsUndefined() || argument->IsNull()) {
                    raw.push_back(std::nullopt);
                    continue;
                }
                Value value;
                if (!from_v8(argument, value)) {
                    fail("parameter " + std::to_string(raw.size()) + " has an unsupported type");
                    return true;
                }
                raw.push_back(std::move(value));
            }
            if (promise) {
                dispatch_async_script_call(function->id, std::move(raw), promise);
                return true;
            }
            const auto result = registry.invoke(function->id, raw, kScript);
            if (!result.ok()) {
                exception = CefString(result.error());
                return true;
            }
            retval = to_v8(result.value());
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[Bridge] callback failed: %s (method=%s)\n", error.what(),
                         function_name.c_str());
            std::fflush(stderr);
            fail(error.what());
            return true;
        } catch (...) {
            std::fprintf(stderr, "[Bridge] callback failed: unknown exception (method=%s)\n",
                         function_name.c_str());
            std::fflush(stderr);
            fail("unknown exception");
            return true;
        }
        return true;
    }

   private:
    Host::ScriptBindingFactory factory_ = nullptr;
    // Shared with queued tasks, accessed only by the FIFO worker.
    std::shared_ptr<Host::ScriptBinding> binding_;
    IMPLEMENT_REFCOUNTING(DynamicV8Handler);
};

/// 把一个上下文与注册表同步：新增函数挂上、已注销的摘掉。
void sync_context(const CefRefPtr<CefV8Context>& context) {
    if (!context || !context->IsValid() || !context->Enter()) {
        return;
    }

    const auto page = page_bridge(context);
    if (!page) {
        context->Exit();
        return;
    }
    auto window = context->GetGlobal();
    auto bridge = window->GetValue(kBridgeObjectName);
    if (!bridge || !bridge->IsObject()) {
        bridge = CefV8Value::CreateObject(nullptr, nullptr);
        window->SetValue(kBridgeObjectName, bridge, V8_PROPERTY_ATTRIBUTE_NONE);
    }

    const auto functions = available_functions(*page);
    std::set<std::string> wanted(functions.begin(), functions.end());
    if (!page->functions.empty()) wanted.insert(kListFunctionName);
    if (page->rpc) wanted.insert(kRpcEndpoint);
    if (page->bindings.reflection) wanted.insert(kReflection);

    std::vector<CefString> existing;
    bridge->GetKeys(existing);
    for (const auto& key : existing) {
        if (wanted.count(key.ToString()) == 0) {
            bridge->DeleteValue(key);
        }
    }

    CefRefPtr<CefV8Handler> handler = new DynamicV8Handler();
    for (const auto& function : wanted) {
        // Registry refreshes must not invalidate a document's live object references.
        if (function == kReflection && bridge->HasValue(function)) continue;
        bridge->SetValue(function, CefV8Value::CreateFunction(function, handler),
                         V8_PROPERTY_ATTRIBUTE_NONE);
    }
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

// File selections belong to the requesting document, including across same-URL reloads.
class PickPathCallback final : public CefRunFileDialogCallback {
   public:
    explicit PickPathCallback(std::uint64_t reply) : reply_(reply) {}
    void OnFileDialogDismissed(const std::vector<CefString>& paths) override {
        post_script_result(reply_, paths.empty() || paths.front().empty()
                                       ? Value(nullptr) : Value(paths.front().ToString()));
    }

   private:
    std::uint64_t reply_;
    IMPLEMENT_REFCOUNTING(PickPathCallback);
};

void run_pick_path_on_ui_thread(int browser_id, std::uint64_t reply, std::string title,
                                std::string filter_list, bool folder) {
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
    for (const auto& browser : live_browsers()) {
        if (browser->GetIdentifier() != browser_id) continue;
        const auto host = browser->GetHost();
        if (!host) {
            continue;
        }
        host->RunFileDialog(folder ? FILE_DIALOG_OPEN_FOLDER : FILE_DIALOG_OPEN, title,
                            CefString(), filters, new PickPathCallback(reply));
        return;
    }
    post_script_result(reply, Value(nullptr));
}

void pick_path(int browser_id, std::uint64_t reply, const std::string& title,
               const std::string& filter_list, bool folder) {
    auto task = CefCreateClosureTask(base::BindOnce(&run_pick_path_on_ui_thread, browser_id,
                                                   reply, title, filter_list, folder));
    if (!CefPostTask(TID_UI, task)) post_script_result(reply, Value(nullptr));
}

class DynamicRenderProcessHandler final : public CefRenderProcessHandler {
   public:
    void OnBrowserCreated(CefRefPtr<CefBrowser>, CefRefPtr<CefDictionaryValue>) override {
        // Cross-origin navigations can create two browsers with the same ID.
        std::lock_guard lock(g_contexts_mutex);
        ++g_renderer_browsers;
    }

    void OnBrowserDestroyed(CefRefPtr<CefBrowser>) override {
        // This callback runs *before* renderer-side destruction. Acknowledge
        // on the next turn, after CEF has unwound the callback and its refs.
        auto runner = CefTaskRunner::GetForCurrentThread();
        if (!runner || !runner->PostTask(CefCreateClosureTask(base::BindOnce(&renderer_browser_released))))
            renderer_browser_released();
    }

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
        release_script_context(context);
        {
            std::lock_guard<std::mutex> lock(g_contexts_mutex);
            g_contexts.erase(std::remove_if(g_contexts.begin(), g_contexts.end(),
                                            [&](const CefRefPtr<CefV8Context>& entry) {
                                                return !entry || entry->IsSame(context);
                                            }),
                             g_contexts.end());
        }
        (void)frame;
    }

   private:
    IMPLEMENT_REFCOUNTING(DynamicRenderProcessHandler);
};

}  // namespace

void configure_page_bridge(std::string entry, std::set<std::string> functions, RpcEndpoint rpc, Host::PageBindings bindings) {
    if (!bindings.file_dialog.empty()) functions.insert(bindings.file_dialog);
    auto url = local_path_to_url(entry);
    std::lock_guard lock(bridge_mutex);
    policy = std::make_shared<const PageBridge>(PageBridge{std::move(url), std::move(functions), rpc, std::move(bindings)});
}

void refresh_dynamic_functions_now() {
    sync_all_contexts();
}

bool cef_renderer_idle() {
    std::lock_guard lock(g_contexts_mutex);
    return g_renderer_browsers == 0 && g_contexts.empty();
}

CefRefPtr<CefRenderProcessHandler> create_cef_render_process_handler() {
    return new DynamicRenderProcessHandler();
}

}  // namespace Corona::Html
