#include <nlohmann/json.hpp>
#include <host/html/dynamic_bridge.h>

#include <include/base/cef_callback.h>
#include <include/cef_browser.h>
#include <include/cef_dialog_handler.h>
#include <include/cef_frame.h>
#include <include/cef_task.h>
#include <include/cef_v8.h>
#include <wrapper/cef_closure_task.h>

#include <memory>
#include <map>
#include <mutex>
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
using Data = Host::ScriptValue;

constexpr const char* kBridgeObjectName = "coronaNative";
constexpr const char* kReflection = "__reflection";
constexpr const char* kRpcEndpoint = "__rpcEndpoint";

// V8 handles stay on the renderer. The CEF UI thread only checks for
// outstanding browsers and contexts while draining a single-process shutdown.
std::mutex g_contexts_mutex;
std::size_t g_contexts = 0;
std::size_t g_renderer_browsers = 0;

void renderer_browser_released() {
    std::lock_guard lock(g_contexts_mutex);
    --g_renderer_browsers;
}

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

}  // namespace

CefRefPtr<CefV8Value> to_v8(const Host::ScriptValue& value) {
    return script_value(value);
}

namespace {
struct PageBridge {
    std::string url;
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

void pick_path(int browser_id, std::uint64_t reply, const std::string& title,
               const std::string& filter_list, bool folder);

// Only the renderer may own V8 handles. Engine callbacks capture a mailbox
// and a task runner, never a JS function or a context.
struct SceneMailbox {
    std::mutex mutex;
    Data batch;
};
struct SceneWatch {
    CefRefPtr<CefV8Context> context;
    CefRefPtr<CefV8Value> callback;
    std::shared_ptr<void> subscription;
};
thread_local std::map<unsigned, SceneWatch> watches;
thread_local unsigned next_watch = 0;

void deliver_scene(unsigned id, std::shared_ptr<SceneMailbox> mailbox) {
    const auto it = watches.find(id);
    if (it == watches.end()) return;
    auto context = it->second.context;
    auto callback = it->second.callback;
    Data batch;
    {
        std::lock_guard lock(mailbox->mutex);
        batch.swap(mailbox->batch);
    }
    if (!context->IsValid() || !context->Enter()) return;
    try {
        callback->ExecuteFunction(nullptr, {to_v8(batch)});
    } catch (...) {
        // Preserve the renderer context stack even if conversion failed.
    }
    context->Exit();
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
        // A function reference can outlive a navigation or be passed to a frame.
        const auto context = CefV8Context::GetCurrentContext();
        const auto page = page_bridge(context);
        const auto caller = CefV8Context::GetEnteredContext();
        if (!page || (caller && !caller->IsSame(context))) {
            exception = "Native bridge unavailable";
            return true;
        }
        if (page->bindings.subscribe_scene && function_name == "__unsubscribeScene") {
            if (arguments.size() == 1 && arguments[0]->IsUInt()) {
                auto it = watches.find(arguments[0]->GetUIntValue());
                if (it != watches.end() && it->second.context->IsSame(context)) watches.erase(it);
            }
            retval = CefV8Value::CreateUndefined();
            return true;
        }
        if (page->bindings.subscribe_scene && function_name == "__subscribeScene") {
            try {
                if (arguments.size() != 2 || !arguments[0]->IsUInt() || !arguments[1]->IsFunction())
                    throw std::runtime_error("Expected scene id and callback");
                const auto id = ++next_watch;
                auto runner = context->GetTaskRunner();
                auto mailbox = std::make_shared<SceneMailbox>();
                auto token = page->bindings.subscribe_scene(arguments[0]->GetUIntValue(),
                    [id, runner, mailbox](Data batch) {
                        std::lock_guard lock(mailbox->mutex);
                        auto& pending = mailbox->batch;
                        if (!pending.is_null()) {
                            auto& events = pending["events"];
                            if (batch["reset_required"] == true || events.size() + batch["events"].size() > 1024) {
                                pending["reset_required"] = true;
                                events.clear();
                            }
                            for (auto& event : batch["events"])
                                if (pending["reset_required"] == false || event["kind"] == "SceneReset")
                                    events.push_back(std::move(event));
                            pending["sequence"] = batch["sequence"];
                            return;
                        }
                        pending = std::move(batch);
                        if (!runner->PostTask(CefCreateClosureTask(base::BindOnce(&deliver_scene, id, mailbox))))
                            pending = nullptr;
                    });
                if (!token) throw std::runtime_error("Scene unavailable");
                watches.emplace(id, SceneWatch{context, arguments[1], std::move(token)});
                retval = CefV8Value::CreateUInt(id);
            } catch (const std::exception& e) {
                exception = e.what();
            }
            return true;
        }
        if (function_name == kRpcEndpoint && page->rpc) {
            retval = CefV8Value::CreateString(page->rpc());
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
                    return (*binding)(op, params);
                }, retval);
            } catch (const std::exception& e) {
                exception = e.what();
            }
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
        exception = "Native function unavailable";
        return true;
    }

   private:
    Host::ScriptBindingFactory factory_ = nullptr;
    // Shared with queued tasks, accessed only by the FIFO worker.
    std::shared_ptr<Host::ScriptBinding> binding_;
    IMPLEMENT_REFCOUNTING(DynamicV8Handler);
};

// Install only the capabilities assigned to this document. No registry access in CEF.
void install_page_bindings(const CefRefPtr<CefV8Context>& context) {
    if (!context || !context->IsValid()) return;
    const auto page = page_bridge(context);
    if (!page || !context->Enter()) return;
    auto bridge = CefV8Value::CreateObject(nullptr, nullptr);
    CefRefPtr<CefV8Handler> handler = new DynamicV8Handler();
    auto expose = [&](const std::string& name) {
        bridge->SetValue(name, CefV8Value::CreateFunction(name, handler), V8_PROPERTY_ATTRIBUTE_NONE);
    };
    if (page->bindings.subscribe_scene) {
        expose("__subscribeScene");
        expose("__unsubscribeScene");
    }
    if (page->rpc) expose(kRpcEndpoint);
    if (page->bindings.reflection) expose(kReflection);
    if (!page->bindings.file_dialog.empty()) expose(page->bindings.file_dialog);
    context->GetGlobal()->SetValue(kBridgeObjectName, bridge, V8_PROPERTY_ATTRIBUTE_NONE);
    context->Exit();
}

// File selections belong to the requesting document, including across same-URL reloads.
class PickPathCallback final : public CefRunFileDialogCallback {
   public:
    explicit PickPathCallback(std::uint64_t reply) : reply_(reply) {}
    void OnFileDialogDismissed(const std::vector<CefString>& paths) override {
        post_script_result(reply_, paths.empty() || paths.front().empty()
                                       ? Data(nullptr) : Data(paths.front().ToString()));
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
    post_script_result(reply, nullptr);
}

void pick_path(int browser_id, std::uint64_t reply, const std::string& title,
               const std::string& filter_list, bool folder) {
    auto task = CefCreateClosureTask(base::BindOnce(&run_pick_path_on_ui_thread, browser_id,
                                                   reply, title, filter_list, folder));
    if (!CefPostTask(TID_UI, task)) post_script_result(reply, nullptr);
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
            ++g_contexts;
        }
        install_page_bindings(context);
    }

    void OnContextReleased(CefRefPtr<CefBrowser> browser,
                           CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefV8Context> context) override {
        (void)browser;
        std::erase_if(watches, [&](const auto& item) { return item.second.context->IsSame(context); });
        release_script_context(context);
        {
            std::lock_guard<std::mutex> lock(g_contexts_mutex);
            --g_contexts;
        }
        (void)frame;
    }

   private:
    IMPLEMENT_REFCOUNTING(DynamicRenderProcessHandler);
};

}  // namespace

void configure_page_bridge(std::string entry, RpcEndpoint rpc, Host::PageBindings bindings) {
    auto url = local_path_to_url(entry);
    std::lock_guard lock(bridge_mutex);
    policy = std::make_shared<const PageBridge>(PageBridge{std::move(url), rpc, std::move(bindings)});
}

bool cef_renderer_idle() {
    std::lock_guard lock(g_contexts_mutex);
    return g_renderer_browsers == 0 && g_contexts == 0;
}

CefRefPtr<CefRenderProcessHandler> create_cef_render_process_handler() {
    return new DynamicRenderProcessHandler();
}

}  // namespace Corona::Html
