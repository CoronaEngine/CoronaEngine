#include <nlohmann/json.hpp>
// Runtime argument validation and the dynamic registry, without CEF: these are the pieces the
// V8 handler relies on, so they are worth testing on their own.

#include <services/reflection/reflection.h>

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

using namespace Corona::Reflection;

void test_arguments() {
    Registry registry;
    Registration batch;
    batch.function("log", +[](const std::string& message, std::int64_t level) {
        return message + std::to_string(level);
    }).param("message").param("level", std::int64_t{1});
    batch.function("scale", +[](double x) { return x; }).param("factor");
    batch.function("spawn", +[](const Data& spec) { return spec.dump(); }).param("spec");
    batch.function("optional", +[](std::string s) { return s; }).param("s", "default");
    batch.function("echo", [](const std::vector<Value>& args) { return args.front(); },
                   {{"value", typeid(Value)}});
    batch.function("variadic", [](const std::vector<Value>& args) { return Value(args.size()); },
                   {{"message", typeid(std::string)}}, true);
    auto owner = registry.commit(std::move(batch));
    CHECK(owner.ok());

    const auto missing = registry.invoke("log", {std::nullopt, std::nullopt});
    CHECK(!missing.ok() && missing.error().find("message") != std::string::npos);
    const auto present = registry.invoke("log", {Value("hello"), std::nullopt});
    CHECK(present.ok() && present.value().get<std::string>() == "hello1");
    CHECK(registry.invoke("optional", {}).value().get<std::string>() == "default");
    CHECK(!registry.invoke("optional", {Value{}}).ok());
    const auto wrong = registry.invoke("log", {Value(true)});
    CHECK(!wrong.ok() && wrong.error().find("message") != std::string::npos);
    CHECK(wrong.error().find("string") != std::string::npos);
    CHECK(registry.invoke("scale", {Value(std::int64_t{2})}).value().get<double>() == 2.0);
    CHECK(!registry.invoke("scale", {Value("2")}).ok());
    const Arguments excess{Value("a"), Value(std::int64_t{2}), Value("extra")};
    CHECK(registry.invoke("variadic", excess).value().get<std::size_t>() == 3);
    CHECK(!registry.invoke("variadic", {Value("a"), std::nullopt}).ok());
    CHECK(registry.invoke("log", excess).error().find("too many") != std::string::npos);
    for (const auto& value : {Value(true), Value(std::int64_t{3}), Value(1.5), Value("s")}) {
        CHECK(registry.invoke("echo", {value}).value().type() == value.type());
    }
    const Data json = Data::parse(R"({"name":"x"})");
    CHECK(registry.invoke("spawn", {Value(json)}).value().get<std::string>() == json.dump());
    CHECK(!registry.invoke("spawn", {Value(json.dump())}).ok());
}

void test_registry() {
    Registry registry;
    auto add = [&] {
        Registration batch;
        batch.function("log", +[](std::string message) { return message; }).param("message");
        return registry.commit(std::move(batch));
    };
    auto first = add();
    CHECK(first.ok() && registry.names().size() == 1);
    const auto id = registry.find_function("log")->id;
    CHECK(!registry.find_function("missing"));
    CHECK(!add().ok());
    CHECK(registry.find_function("log")->id == id);
    first.reset();
    CHECK(registry.names().empty());
    auto second = add();
    CHECK(second.ok() && registry.find_function("log")->id != id);
    CHECK(!registry.invoke(id, {Value("hi")}).ok());
    Registration invalid;
    invalid.function("empty", std::function<Value(const std::vector<Value>&)>{}, {});
    CHECK(!registry.commit(std::move(invalid)).ok());
}

}  // namespace

int main() {
    test_arguments();
    test_registry();
    return g_failures == 0 ? 0 : 1;
}
