#pragma once

// 运行时动态接口注入：调用方在运行时描述"有哪些函数、每个函数收什么参数"，CEF 层在页面
// 上下文创建（或热刷新）时把它们挂成 `window.coronaNative.<name>`。没有编译期模板，也不
// 需要为每个接口手写 V8 绑定。
//
// 用法：
//
//   Corona::DynamicBinding::DynamicFuncDesc desc;
//   desc.name = "ping";
//   desc.params = {
//       {"message", ValType::String, false, {}},
//       {"repeat",  ValType::Int,    true,  std::int64_t{1}},
//   };
//   desc.callback = [](const DynamicArgs& args) -> DynamicValue {
//       return std::get<std::string>(args[0]);
//   };
//   Corona::DynamicBinding::register_dynamic_function(std::move(desc));
//
// 回调在 renderer 线程执行（本工程的 CEF 是单进程 + 主线程消息循环，所以就是引擎主线程）。

#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Corona::DynamicBinding {

/// 运行时值类型。Any 接受任何类型，用于"调用方自由决定"的参数。
/// 运行时值类型。Any 接受任何类型；Json 只接受对象/数组（见 JsonText）。
enum class ValType { Any, Bool, Int, Double, String, Json };

/// 统一动态值容器。对象/数组用 JSON 字符串承载，避免把 JSON 库拉进 CEF 层。
/// 结构化值（对象/数组）的 JSON 文本。V8 侧用 JSON.stringify / JSON.parse 互转。
struct JsonText {
    std::string text;
};

using DynamicValue =
    std::variant<std::monostate, bool, std::int64_t, double, std::string, JsonText>;

using DynamicArgs = std::vector<DynamicValue>;
using DynamicCallback = std::function<DynamicValue(const DynamicArgs&)>;

struct ParamSpec {
    std::string name;
    ValType type = ValType::Any;
    bool optional = false;
    DynamicValue default_value{std::monostate{}};
};

struct DynamicFuncDesc {
    std::string name;
    std::vector<ParamSpec> params;
    bool is_variadic = false;
    DynamicCallback callback;
};

const char* to_string(ValType type);
bool matches_type(const DynamicValue& value, ValType type);

// -----------------------------------------------------------------------------
// 参数描述工厂：把"类型 → 运行时描述"收敛到一处，将来接反射时只改这些 traits。
// -----------------------------------------------------------------------------

template <class T>
concept DynamicStringLike =
    std::is_convertible_v<const T&, std::string_view>;

/// 编译期类型 → 运行时值类型。结构体/容器一律按 Json（对象/数组）处理。
template <class T>
constexpr ValType value_type_of() {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, bool>) {
        return ValType::Bool;
    } else if constexpr (std::is_same_v<U, JsonText>) {
        return ValType::Json;
    } else if constexpr (std::is_integral_v<U>) {
        return ValType::Int;
    } else if constexpr (std::is_floating_point_v<U>) {
        return ValType::Double;
    } else if constexpr (DynamicStringLike<U>) {
        return ValType::String;
    } else {
        return ValType::Json;
    }
}

/// 编译期值 → DynamicValue（供默认值使用）。
template <class T>
DynamicValue to_dynamic_value(T&& value) {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, bool>) {
        return value;
    } else if constexpr (std::is_same_v<U, JsonText>) {
        return value;
    } else if constexpr (std::is_integral_v<U>) {
        return static_cast<std::int64_t>(value);
    } else if constexpr (std::is_floating_point_v<U>) {
        return static_cast<double>(value);
    } else if constexpr (DynamicStringLike<U>) {
        return std::string{value};
    } else {
        static_assert(sizeof(U) == 0, "unsupported default value type");
    }
}

/// 必填参数。
template <class T>
ParamSpec param(std::string name) {
    return ParamSpec{std::move(name), value_type_of<T>(), false, std::monostate{}};
}

/// 带默认值的可选参数；类型由默认值推导。
template <class T>
ParamSpec param(std::string name, T&& default_value) {
    return ParamSpec{std::move(name), value_type_of<T>(), true,
                     to_dynamic_value(std::forward<T>(default_value))};
}

/// 按描述校验并补全参数。`raw` 与实参一一对应，nullopt 表示 undefined 或缺失。
std::optional<DynamicArgs> prepare_arguments(const DynamicFuncDesc& desc,
                                             const std::vector<std::optional<DynamicValue>>& raw,
                                             std::string& error);

/// 全局注册表，任意线程可读写。
class DynamicFunctionRegistry {
   public:
    static DynamicFunctionRegistry& instance();

    bool add(DynamicFuncDesc desc);
    bool remove(const std::string& name);
    [[nodiscard]] std::optional<DynamicFuncDesc> find(const std::string& name) const;
    [[nodiscard]] std::vector<DynamicFuncDesc> snapshot() const;
    [[nodiscard]] std::size_t size() const;
    void clear();

   private:
    DynamicFunctionRegistry() = default;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, DynamicFuncDesc> functions_;
};

bool register_dynamic_function(DynamicFuncDesc desc);
bool unregister_dynamic_function(const std::string& name);
std::size_t dynamic_function_count();

/// 把当前注册表同步到所有已创建的页面上下文：新增的挂上、注销的摘掉。
/// 任意线程可调用；V8 操作会投递到 renderer 线程执行。
void refresh_dynamic_functions();

/// 动态事件 sink：由宿主传输层（CEF V8 桥）安装。publish_dynamic_event 可在任意线程调用，
/// sink 在调用线程上同步执行；未安装 sink 时事件被丢弃。
using DynamicEventSink = std::function<void(const std::string& name, const std::string& json)>;
void set_dynamic_event_sink(DynamicEventSink sink);
void publish_dynamic_event(const std::string& name, const std::string& json);

}  // namespace Corona::DynamicBinding