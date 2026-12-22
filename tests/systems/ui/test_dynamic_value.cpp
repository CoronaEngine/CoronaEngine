// Runtime argument validation and the dynamic registry, without CEF: these are the pieces the
// V8 handler relies on, so they are worth testing on their own.

#include <services/dynamic_binding/dynamic_binding.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using Corona::DynamicBinding::DynamicArgs;
using Corona::DynamicBinding::DynamicFuncDesc;
using Corona::DynamicBinding::DynamicFunctionRegistry;
using Corona::DynamicBinding::DynamicValue;
using Corona::DynamicBinding::ParamSpec;
using Corona::DynamicBinding::prepare_arguments;
using Corona::DynamicBinding::ValType;
using Corona::DynamicBinding::value_type_of;
using Corona::DynamicBinding::param;
using Corona::DynamicBinding::JsonText;

DynamicFuncDesc make_desc() {
    DynamicFuncDesc desc;
    desc.name = "log";
    desc.params = {
        ParamSpec{"message", ValType::String, false, std::monostate{}},
        ParamSpec{"level", ValType::Int, true, std::int64_t{1}},
    };
    desc.callback = [](const DynamicArgs&) -> DynamicValue { return true; };
    return desc;
}

void test_required_argument() {
    auto desc = make_desc();
    std::string error;

    const auto missing = prepare_arguments(desc, {std::nullopt, std::nullopt}, error);
    CHECK(!missing.has_value());
    CHECK(error.find("message") != std::string::npos);

    const auto present = prepare_arguments(
        desc, {DynamicValue{std::string{"hello"}}, std::nullopt}, error);
    CHECK(present.has_value());
    CHECK(present->size() == 2);
    CHECK(std::get<std::string>((*present)[0]) == "hello");
    CHECK(std::get<std::int64_t>((*present)[1]) == 1);  // 默认值补全
}

void test_type_mismatch() {
    auto desc = make_desc();
    std::string error;

    const auto wrong = prepare_arguments(desc, {DynamicValue{true}, std::nullopt}, error);
    CHECK(!wrong.has_value());
    CHECK(error.find("message") != std::string::npos);
    CHECK(error.find("string") != std::string::npos);
}

void test_numeric_widening() {
    DynamicFuncDesc desc;
    desc.name = "scale";
    desc.params = {ParamSpec{"factor", ValType::Double, false, std::monostate{}}};
    desc.callback = [](const DynamicArgs&) -> DynamicValue { return std::monostate{}; };

    std::string error;
    const auto from_int = prepare_arguments(desc, {DynamicValue{std::int64_t{2}}}, error);
    CHECK(from_int.has_value());  // int 可以喂给 double 参数

    const auto from_string = prepare_arguments(desc, {DynamicValue{std::string{"2"}}}, error);
    CHECK(!from_string.has_value());
}

void test_variadic() {
    auto desc = make_desc();
    desc.is_variadic = true;
    std::string error;

    const auto extra = prepare_arguments(
        desc, {DynamicValue{std::string{"a"}}, DynamicValue{std::int64_t{2}},
               DynamicValue{std::string{"extra"}}},
        error);
    CHECK(extra.has_value());
    CHECK(extra->size() == 3);

    auto fixed = make_desc();
    std::string fixed_error;
    const auto rejected = prepare_arguments(
        fixed, {DynamicValue{std::string{"a"}}, DynamicValue{std::int64_t{2}},
                DynamicValue{std::string{"extra"}}},
        fixed_error);
    CHECK(!rejected.has_value());
    CHECK(fixed_error.find("too many") != std::string::npos);
}

void test_any_accepts_everything() {
    DynamicFuncDesc desc;
    desc.name = "echo";
    desc.params = {ParamSpec{"value", ValType::Any, false, std::monostate{}}};
    desc.callback = [](const DynamicArgs&) -> DynamicValue { return std::monostate{}; };

    std::string error;
    for (const DynamicValue& value : {DynamicValue{true}, DynamicValue{std::int64_t{3}},
                                      DynamicValue{1.5}, DynamicValue{std::string{"s"}}}) {
        CHECK(prepare_arguments(desc, {value}, error).has_value());
    }
}

void test_registry() {
    auto& registry = DynamicFunctionRegistry::instance();
    registry.clear();
    CHECK(registry.size() == 0);

    auto desc = make_desc();
    CHECK(registry.add(desc));
    CHECK(registry.size() == 1);
    CHECK(registry.find("log").has_value());
    CHECK(!registry.find("missing").has_value());

    // 同名注册即覆盖。
    desc.params.clear();
    CHECK(registry.add(desc));
    CHECK(registry.size() == 1);
    CHECK(registry.find("log")->params.empty());

    // 无名或没有回调的描述被拒绝。
    DynamicFuncDesc invalid;
    CHECK(!registry.add(invalid));
    DynamicFuncDesc no_callback;
    no_callback.name = "empty";
    CHECK(!registry.add(no_callback));

    CHECK(registry.remove("log"));
    CHECK(!registry.remove("log"));
    registry.clear();
}

void test_param_factory() {
    CHECK(value_type_of<bool>() == ValType::Bool);
    CHECK(value_type_of<int>() == ValType::Int);
    CHECK(value_type_of<std::int64_t>() == ValType::Int);
    CHECK(value_type_of<float>() == ValType::Double);
    CHECK(value_type_of<double>() == ValType::Double);
    CHECK(value_type_of<std::string>() == ValType::String);
    CHECK(value_type_of<const char*>() == ValType::String);
    CHECK(value_type_of<JsonText>() == ValType::Json);

    struct SomeStruct { int x; };
    CHECK(value_type_of<SomeStruct>() == ValType::Json);

    const auto required = param<int>("count");
    CHECK(required.type == ValType::Int);
    CHECK(!required.optional);

    const auto optional = param<std::string>("tag", "default");
    CHECK(optional.type == ValType::String);
    CHECK(optional.optional);
    CHECK(std::get<std::string>(optional.default_value) == "default");
}

void test_json_parameter() {
    DynamicFuncDesc desc;
    desc.name = "spawn";
    desc.params = {param<JsonText>("spec")};
    desc.callback = [](const DynamicArgs&) -> DynamicValue { return true; };

    std::string error;
    const auto object = prepare_arguments(
        desc, {DynamicValue{JsonText{R"({"name":"x"})"}}}, error);
    CHECK(object.has_value());
    CHECK(std::get<JsonText>((*object)[0]).text == R"({"name":"x"})");

    // 字符串不能喂给 json 参数：结构化参数必须来自对象/数组。
    const auto as_string = prepare_arguments(desc, {DynamicValue{std::string{"{}"}}}, error);
    CHECK(!as_string.has_value());
}

void test_missing_and_explicit_null() {
    DynamicFuncDesc desc;
    desc.params = {param<std::string>("message", "default")};
    std::string error;
    const auto missing = prepare_arguments(desc, {std::nullopt}, error);
    CHECK(missing && std::get<std::string>(missing->at(0)) == "default");
    CHECK(!prepare_arguments(desc, {DynamicValue{std::monostate{}}}, error));
}

}  // namespace

int main() {
    test_missing_and_explicit_null();
    test_required_argument();
    test_type_mismatch();
    test_numeric_widening();
    test_variadic();
    test_any_accepts_everything();
    test_registry();
    test_registry();
    test_param_factory();
    test_json_parameter();

    if (g_failures == 0) {
        std::printf("DynamicValueTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}