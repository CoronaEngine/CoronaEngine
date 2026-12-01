#pragma once

// 运行时动态接口注入：调用方在运行时描述"有哪些函数、每个函数收什么参数"，CEF 层在页面
// 上下文创建（或热刷新）时把它们挂成 `window.coronaNative.<name>`。没有编译期模板，也不
// 需要为每个接口手写 V8 绑定。
//
// 用法：
//
//   Corona::Systems::UI::DynamicFuncDesc desc;
//   desc.name = "ping";
//   desc.params = {
//       {"message", ValType::String, false, {}},
//       {"repeat",  ValType::Int,    true,  std::int64_t{1}},
//   };
//   desc.callback = [](const DynamicArgs& args) -> DynamicValue {
//       return std::get<std::string>(args[0]);
//   };
//   Corona::Systems::UI::register_dynamic_function(std::move(desc));
//
// 回调在 renderer 线程执行（本工程的 CEF 是单进程 + 主线程消息循环，所以就是引擎主线程）。

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Corona::Systems::UI {

/// 运行时值类型。Any 接受任何类型，用于"调用方自由决定"的参数。
enum class ValType { Any, Bool, Int, Double, String };

/// 统一动态值容器。对象/数组用 JSON 字符串承载，避免把 JSON 库拉进 CEF 层。
using DynamicValue = std::variant<std::monostate, bool, std::int64_t, double, std::string>;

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

}  // namespace Corona::Systems::UI
