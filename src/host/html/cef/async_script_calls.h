#pragma once

#include <include/cef_v8.h>
#include <services/reflection/invocation.h>

namespace Corona::Html {

// These functions require the calling document's renderer thread.
CefRefPtr<CefV8Value> to_v8(const Reflection::Value& value);
void dispatch_async_script_call(Reflection::FunctionId function, Reflection::Arguments args,
                                CefRefPtr<CefV8Value> promise);
void release_script_context(CefRefPtr<CefV8Context> context);

// Close admission and disconnect the worker before CEF teardown. The engine
// drains its task pool separately, after signalling the scene command channel.
void stop_async_script_calls();

}  // namespace Corona::Html
