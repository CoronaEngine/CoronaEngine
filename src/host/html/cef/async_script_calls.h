#pragma once

#include <cstdint>
#include <functional>
#include <include/cef_v8.h>
#include <host/script_binding.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace Corona::Html {

// These functions require the calling document's renderer thread.
CefRefPtr<CefV8Value> to_v8(const Host::ScriptValue& value);
std::uint64_t reserve_script_reply(CefRefPtr<CefV8Value> promise);
// Safe on the UI or worker thread. Released documents discard late replies.
void post_script_result(std::uint64_t id, Host::ScriptValue value,
                        std::optional<std::string> error = std::nullopt);
void dispatch_async_script_task(std::function<Host::ScriptValue()> task, CefRefPtr<CefV8Value> promise);
void release_script_context(CefRefPtr<CefV8Context> context);

// Close admission and disconnect the worker before CEF teardown. The engine
// drains its task pool separately, after signalling the scene command channel.
void stop_async_script_calls();

}  // namespace Corona::Html
