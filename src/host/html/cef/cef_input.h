#pragma once

#include <host/html/html_input.h>
#include <include/cef_browser.h>

namespace Corona::Html {

// Called on the browser UI thread. Composition state belongs to this view.
void dispatch_input(CefRefPtr<CefBrowser> browser, const Input& input, bool& composing);

}  // namespace Corona::Html
