#pragma once

#include <host/script_binding.h>
#include <set>
#include <string>

namespace Corona::Html {

using RpcEndpoint = std::string (*)();

// Only this main document can use the listed native operations. Configure before loading it.
void configure_page_bridge(std::string entry, std::set<std::string> functions, RpcEndpoint rpc = nullptr,
                           Host::PageBindings bindings = {});

/// 在 renderer 线程立即同步一次注册表（调试与测试用）。
void refresh_dynamic_functions_now();

}  // namespace Corona::Html
