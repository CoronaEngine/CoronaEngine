#include <reflection/host/json_binding.h>
#include <nlohmann/json.hpp>
#include <abi/reflection/api.h>
#include <reflection/core/registry.h>

#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>

namespace fixtures {
enum class Direction : int { Reverse = -1, Forward = 4 };
Direction change_direction(Direction value) { return value; }
struct Options { int amount = 12; };
struct Request { std::vector<std::optional<Options>> entries; };
}

namespace {
using fixtures::Request;
using namespace Corona;
using namespace Host::JsonBinding;
using Data = Host::ScriptValue;

struct Counter {
    int value = 3;
    int read() const { return value; }
    void write(int n) { value = n; }
    int next() { return ++value; }
    int level() const noexcept { return value; }
    void set_level(const int& n) { value = n; }
    int twice() const { return 2 * value; }
    int times(int factor) const { return factor * value; }
};
auto counter = std::make_shared<Counter>();

void check(bool ok) {
    if (!ok) throw std::runtime_error("unexpected JSON binding result");
}

void denied(auto operation) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("unexpected script access");
}
}  // namespace

int main() try {
    Reflection::Registration registry{Reflection::Access::Api};
    registry.object_type<Counter>("Counter").meta("tools", true)
        .property("value", &Counter::read, &Counter::write).meta("doc", "Current count")
        .property("hidden", &Counter::read).meta("tools", false)
        .members<&Counter::set_level, &Counter::next, &Counter::twice, &Counter::level, &Counter::times>();
    registry.reflect<&fixtures::change_direction>().meta("tools", true);
    registry.reflect("amount", +[](const Request& input) { return input.entries.at(1)->amount; })
        .param("input").meta("tools", true);
    registry.function("lookup", +[](int id) {
        if (id != 7) throw std::runtime_error("unknown counter");
        return Reflection::runtime_registry().observe(std::weak_ptr(counter));
    }).param("id").meta("tools", true).meta("editor", false);
    registry.function("sum", +[](int a, int b) { return a + b; }).param("a").param("b", 10).meta("tools", false);
    registry.function("mix", +[](int a, int b) { return a + b; }).param("a", 8).param("b");
    using Groups = std::map<std::string, std::vector<std::optional<int>>>;
    registry.function("groups", +[](Groups groups) { return groups; }).param("groups");
    registry.function("maybe", +[](std::optional<int> n) { return n; })
        .param("n", Reflection::Value(std::optional<int>{7}));
    auto owner = Reflection::runtime_registry().commit(std::move(registry));
    check(owner.ok());
    const auto& api = *Reflection::api(ABI_VERSION);

    denied([] { bind_reflection(reflection_api{}, {}); });
    auto empty = bind_reflection(api, {});
    check(empty("describe", {})["functions"].empty());
    const Data lookup = {{"name", "lookup"}, {"args", {7}}};
    denied([&] { empty("invoke", lookup); });

    auto runtime = bind_reflection(api);
    auto complete = runtime("describe", {});
    const Data details = {{"includeMetadata", true}};
    auto rich = runtime("describe", details);
    check(!complete.contains("typeInfo") && !complete["functions"]["sum"].contains("metadata"));
    const auto& sum = rich.at("functions").at("sum");
    check(!sum.at("parameters")[0].contains("default") && sum.at("parameters")[1].at("default") == 10);
    check(sum.at("metadata").at("tools") == false && sum.at("variadic") == false &&
          sum.at("threadBound") == false && sum.at("isConst") == false);
    check(rich["functions"]["maybe"]["parameters"][0]["default"] == 7);
    check(rich["typeInfo"]["Counter"]["metadata"]["tools"] == true);
    check(rich["types"]["Counter"]["properties"]["value"]["metadata"]["doc"] == "Current count");
    check(rich["types"]["Counter"]["methods"]["times"]["isConst"] == true);
    check(rich["typeInfo"]["Direction"]["values"]["Forward"] == 4);
    check(rich["typeInfo"]["Direction"]["values"]["Reverse"]["$int"] == "18446744073709551615");
    check(complete["functions"].contains("sum") && complete["functions"].contains("mix"));
    check(complete["types"]["Counter"]["properties"].contains("hidden"));
    auto runtime_ref = runtime("invoke", lookup);
    check(runtime("get", {{"target", runtime_ref}, {"name", "hidden"}}) == 3);

    Policy automatic;
    automatic.exposure = "tools";
    auto generated = bind_reflection(api, automatic);
    auto schema = generated("describe", {});
    check(generated("describe", details) == schema && empty("describe", details) == empty("describe", {}));
    check(schema["functions"].size() == 3 && !schema["functions"].contains("sum"));
    denied([&] { generated("invoke", {{"name", "sum"}, {"args", {1}}}); });
    denied([&] { generated("invoke", {{"name", "mix"}, {"kwargs", {{"b", 1}}}}); });
    check(schema["types"]["Counter"]["methods"].contains("next"));
    check(!schema["types"]["Counter"]["properties"].contains("hidden"));
    check(schema["enums"]["Direction"].size() == 2);
    check(generated("invoke", {{"name", "change_direction"}, {"kwargs", {{"arg0", "reverse"}}}}) == "reverse");
    denied([&] { generated("invoke", {{"name", "change_direction"}, {"args", {"missing"}}}); });
    auto obj = generated("invoke", lookup);
    denied([&] { generated("get", {{"target", obj}, {"name", "hidden"}}); });
    check(schema["types"]["Counter"]["properties"]["level"]["writable"] == true);
    check(schema["types"]["Counter"]["properties"]["twice"]["writable"] == false);
    check(!schema["types"]["Counter"]["methods"].contains("set_level"));
    denied([&] { generated("invoke", {{"target", obj}, {"name", "set_level"}, {"args", {9}}}); });
    generated("set", {{"target", obj}, {"name", "level"}, {"value", 8}});
    check(generated("get", {{"target", obj}, {"name", "twice"}}) == 16);
    check(generated("invoke", {{"target", obj}, {"name", "times"}, {"kwargs", {{"arg0", 3}}}}) == 24);
    generated("set", {{"target", obj}, {"name", "level"}, {"value", 3}});
    Data request = {{"entries", Data::array({nullptr, Data::object()})}};
    auto amount = [&] { return generated("invoke", {{"name", "amount"}, {"kwargs", {{"input", request}}}}); };
    check(amount() == 12);
    request["entries"][1]["amount"] = 7;
    check(amount() == 7);
    request["entries"][1] = Data::object();
    check(amount() == 12);

    Policy policy;
    policy.globals = {"lookup", "sum", "mix", "groups", "maybe"};
    policy.exposure = "tools";
    policy.objects["Counter"].properties = {"value"};
    auto limited = bind_reflection(api, policy);
    check(limited("invoke", {{"name", "sum"}, {"kwargs", {{"b", 3}, {"a", 4}}}}) == 7);
    check(limited("invoke", {{"name", "sum"}, {"args", {3}}}) == 13);
    check(limited("invoke", {{"name", "mix"}, {"kwargs", {{"b", 3}}}}) == 11);
    denied([&] { limited("invoke", {{"name", "sum"}}); });
    denied([&] { limited("invoke", {{"name", "sum"}, {"args", {1, 2, 3}}}); });
    denied([&] { limited("invoke", {{"name", "sum"}, {"args", {1}}, {"kwargs", {{"a", 2}}}}); });
    denied([&] { limited("invoke", {{"name", "sum"}, {"args", {1}}, {"kwargs", {{"x", 2}}}}); });
    const Data groups = {{"rows", {1, nullptr, 0}}, {"empty", Data::array()}};
    check(limited("invoke", {{"name", "groups"}, {"kwargs", {{"groups", groups}}}}) == groups);
    check(limited("invoke", {{"name", "maybe"}}) == 7);
    check(limited("invoke", {{"name", "maybe"}, {"args", {nullptr}}}).is_null());
    check(limited("invoke", {{"name", "maybe"}, {"args", {0}}}) == 0);
    auto ref = limited("invoke", lookup);
    const Data read = {{"target", ref}, {"name", "value"}};
    check(limited("get", read) == 3);
    denied([&] { limited("get", {{"target", ref}, {"name", "hidden"}}); });
    denied([&] { limited("invoke", {{"target", ref}, {"name", "next"}}); });

    policy.objects["Counter"].methods = {"next"};
    policy.resolve = [](const Data& key) {
        return std::vector<Lookup>{{"lookup", key.at("counter").get<uint32_t>()}};
    };
    policy.validate_write = [](std::string_view, std::string_view, const Data& value, const ReadProperty& read) {
        if (value < read("value")) throw std::runtime_error("counter cannot decrease");
    };
    auto writable = bind_reflection(api, policy);
    denied([&] { writable("get", read); });
    const Data target = {{"counter", 7}};
    const Data next = {{"target", target}, {"name", "next"}};
    denied([&] { limited("invoke", next); });
    check(writable("invoke", next) == 4);
    denied([&] { writable("set", {{"target", target}, {"name", "value"}, {"value", 1}}); });
    check(limited("get", read) == 4);
    writable("set", {{"target", target}, {"name", "value"}, {"value", 8}});
    check(limited("get", read) == 8);
    limited("release", {{"target", ref}});
    denied([&] { limited("get", read); });
    policy.globals.clear();
    policy.exposure.clear();
    auto restricted = bind_reflection(api, policy);
    denied([&] { restricted("invoke", next); });
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
