#pragma once

#include <host/script_binding.h>
#include <string>

namespace Corona::Html {

using RpcEndpoint = std::string (*)();

// Only this main document can use the configured capabilities. Configure before loading it.
void configure_page_bridge(std::string entry, RpcEndpoint rpc = nullptr,
                           Host::PageBindings bindings = {});
}  // namespace Corona::Html
