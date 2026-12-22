#include <host/host_dynamic.h>

#include <services/dynamic_binding/dynamic_binding.h>

#include <string>
#include <utility>
#include <variant>

namespace Corona::Host {

void register_host_dynamic_functions() {
    // 运行时动态接口示例：注册一个 ping，页面里 window.coronaNative.ping("hi") 即可调用。
    // 真接口由插件/宿主按同样方式注册，不需要为每个函数手写 V8 绑定。
    Corona::DynamicBinding::DynamicFuncDesc ping;
    ping.name = "ping";
    ping.params = {
        Corona::DynamicBinding::param<std::string>("message"),
    };
    ping.callback = [](const Corona::DynamicBinding::DynamicArgs& args)
        -> Corona::DynamicBinding::DynamicValue {
        return "pong: " + std::get<std::string>(args[0]);
    };
    Corona::DynamicBinding::register_dynamic_function(std::move(ping));
}

}  // namespace Corona::Host
