#include <services/reflection/api.h>
#include <services/reflection/registry.h>

#include <cstdio>
#include <string_view>

namespace {
using namespace Corona::Reflection;
using namespace std::string_view_literals;

#define CHECK(condition)                                                 \
    do {                                                                 \
        if (!(condition)) {                                              \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
            return 1;                                                    \
        }                                                                \
    } while (false)

std::string_view text(const reflection_value& value) {
    if (value.type != VALUE_STRING || !value.text) return {};
    return {value.text, value.text_size};
}

struct Point {
    int x, hidden;
};

struct Counter {
    int read() const { return 1; }
    void write(int) {}
};

enum class Mode : uint8_t { Orbit = 7 };

struct Observed {
    RegistrationResult owner;
    int functions{};
    bool point{}, counter{}, mode{}, hidden{};
};
}  // namespace

int main() {
    auto* table = Corona::Reflection::api(ABI_VERSION);
    CHECK(table);
    CHECK(table->acquire_snapshot(nullptr) == ABI_INVALID_ARGUMENT);
    Registration batch;
    batch.function("hidden", +[] {}).expose_to_editor();
    batch.function(
             "echo", +[](int, std::string value) { return value; })
        .param("index")
        .param("value", "default")
        .meta("group", "tests\0here"sv)
        .expose_to_scripts();
    batch.value_type<Point>("Point")
        .expose_to_scripts()
        .field("x", &Point::x)
        .meta("unit", "px")
        .expose_to_scripts()
        .field("hidden", &Point::hidden);
    batch.object_type<Counter>("Counter")
        .expose_to_scripts()
        .method("read", &Counter::read)
        .expose_to_scripts()
        .method("hidden", &Counter::read)
        .property("current", &Counter::read, &Counter::write)
        .expose_to_scripts()
        .property("hiddenValue", &Counter::read);
    batch.enumeration<Mode>("Mode").expose_to_scripts().value("Orbit", Mode::Orbit);
    struct Hidden {};
    batch.value_type<Hidden>("Hidden").expose_to_editor();

    Observed result{runtime_registry().commit(std::move(batch))};
    CHECK(result.owner.ok());

    const reflection_snapshot* snapshot = nullptr;
    CHECK(table->acquire_snapshot(&snapshot) == ABI_OK && snapshot);
    auto inspect_type = [](void* context, const reflection_type* type) {
        auto& out = *static_cast<Observed*>(context);
        if (type->name == "Hidden"sv) out.hidden = true;
        if (type->name == "Point"sv) {
            if (type->kind != REFLECTION_STRUCTURE || type->field_count != 1) return;
            const auto& field = type->fields[0];
            out.point = field.name == "x"sv && field.get && field.set && field.metadata_count == 1 &&
                        field.metadata[0].key == "unit"sv && text(field.metadata[0].value) == "px"sv;
        }
        if (type->name == "Counter"sv) {
            if (type->kind != REFLECTION_OBJECT || type->property_count != 1 || type->method_count != 1)
                return;
            const auto& prop = type->properties[0];
            const auto& method = type->methods[0];
            out.counter = prop.name == "current"sv && prop.get && prop.set && method.invoke && method.name == "Counter.read"sv &&
                          method.is_const && method.owner.serial == type->id.serial &&
                          method.return_type.serial == prop.type.serial;
        }
        if (type->name == "Mode"sv) {
            out.mode = type->kind == REFLECTION_ENUMERATION && type->underlying_type.serial &&
                       type->value_count == 1 && type->values[0].key == "Orbit"sv &&
                       type->values[0].value.type == VALUE_ENUM &&
                       type->values[0].value.scalar.unsigned_integer == 7;
        }
    };
    for (size_t i = 0; i < snapshot->type_count; ++i) inspect_type(&result, &snapshot->types[i]);
    CHECK(result.point && result.counter && result.mode && !result.hidden);

    auto inspect_function = [](void* context, const reflection_function* fn) {
        auto& out = *static_cast<Observed*>(context);
        // Revoke the registration while still reading the borrowed descriptor.
        out.owner.reset();
        if (fn->name != "echo"sv || !fn->id.serial || fn->parameter_count != 2 ||
            fn->parameters[0].default_value.type != VALUE_MISSING || fn->parameters[1].name != "value"sv ||
            fn->parameters[1].type.serial != fn->return_type.serial ||
            text(fn->parameters[1].default_value) != "default"sv || fn->metadata_count != 1 ||
            fn->metadata[0].key != "group"sv || text(fn->metadata[0].value) != "tests\0here"sv) {
            out.hidden = true;
        }
        ++out.functions;
    };
    for (size_t i = 0; i < snapshot->function_count; ++i) inspect_function(&result, &snapshot->functions[i]);
    table->release_snapshot(snapshot);
    CHECK(table->acquire_snapshot(&snapshot) == ABI_OK && !snapshot->function_count);
    table->release_snapshot(snapshot);
    CHECK(result.functions == 1 && !result.hidden);
}
