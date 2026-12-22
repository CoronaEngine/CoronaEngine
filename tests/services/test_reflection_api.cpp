#include <services/reflection/api.h>
#include <services/reflection/registry.h>

#include <cstdio>
#include <cstdlib>

using namespace Corona::Reflection;
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #condition); \
            std::abort();                                                       \
        }                                                                       \
    } while (0)

namespace {
struct Point {
    int x;
};
struct Counter {
    int n{};
    int read() const { return n; }
    void write(int x) { n = x; }
    int next() { return ++n; }
};
std::shared_ptr<Counter> counter;
struct Outcome {
    abi_status status{};
    reflection_value value{};
    int calls{};
};
void ABI_CALL collect(void* user, abi_status status, const reflection_value* value, const char*) {
    auto& out = *static_cast<Outcome*>(user);
    ++out.calls;
    out.status = status;
    if (!value) return;
    out.value = *value;
    if (value->handle)
        CHECK(api(ABI_VERSION)->retain(value->handle, &out.value.handle) == ABI_OK);
}
}  // namespace

int main() {
    CHECK(!api(1) && !api(2));
    auto* a = api(ABI_VERSION);
    CHECK(a && a->header.size == sizeof(*a) && a->header.version == ABI_VERSION);
    auto& registry = runtime_registry();
    Registration r;
    r.function("echo", +[](Value x) { return x; }).param("x", 5).expose_to_scripts();
    r.function("private", +[] { return 7; });
    r.value_type<Point>("Point").expose_to_scripts().field("x", &Point::x).expose_to_scripts();
    r.function("point", +[] { return Point{4}; }).expose_to_scripts();
    r.object_type<Counter>("Counter").expose_to_scripts().property("n", &Counter::read, &Counter::write).expose_to_scripts().method("next", &Counter::next).expose_to_scripts();
    r.function("counter", +[] { return runtime_registry().observe(std::weak_ptr(counter)); }).expose_to_scripts();
    auto owner = registry.commit(std::move(r));
    CHECK(owner.ok());
    Outcome out;
    reflection_value v{};
    auto id = registry.find_function("echo")->id;
    CHECK(a->invoke_id({id.registry, id.serial}, &v, 1, collect, &out) == ABI_OK);
    CHECK(out.calls == 1 && out.status == ABI_OK && out.value.type == VALUE_NULL);
    reflection_value malformed{};
    malformed.type = VALUE_LIST;
    malformed.count = 1;
    CHECK(a->invoke("echo", &malformed, 1, collect, &out) == ABI_OK && out.status == ABI_INVALID_ARGUMENT);
    malformed.items = &malformed;
    CHECK(a->invoke("echo", &malformed, 1, collect, &out) == ABI_OK && out.status == ABI_INVALID_ARGUMENT);
    reflection_value keys[2]{}, items[2]{};
    keys[0].type = keys[1].type = VALUE_STRING;
    malformed.type = VALUE_MAP;
    malformed.count = 2;
    malformed.keys = keys;
    malformed.items = items;
    CHECK(a->invoke("echo", &malformed, 1, collect, &out) == ABI_OK && out.status == ABI_INVALID_ARGUMENT);
    v.type = VALUE_MISSING;
    CHECK(a->invoke("echo", &v, 1, collect, &out) == ABI_OK && out.value.scalar.integer == 5);
    CHECK(a->invoke("private", nullptr, 0, collect, &out) == ABI_OK && out.status == ABI_NOT_FOUND);
    v.type = VALUE_UINT;
    v.scalar.unsigned_integer = UINT64_MAX;
    CHECK(a->invoke("echo", &v, 1, collect, &out) == ABI_OK && out.value.scalar.unsigned_integer == UINT64_MAX);
    v.type = VALUE_INT;
    v.scalar.integer = 42;
    CHECK(a->invoke("point", nullptr, 0, collect, &out) == ABI_OK && out.value.type == VALUE_STRUCT);
    auto point = out.value.handle;
    CHECK(a->set(point, "x", &v, collect, &out) == ABI_OK && out.status == ABI_OK);
    auto changed = out.value.handle;
    CHECK(a->get(changed, "x", collect, &out) == ABI_OK && out.value.scalar.integer == 42);
    CHECK(a->get(point, "x", collect, &out) == ABI_OK && out.value.scalar.integer == 4);
    CHECK(a->release(point) == ABI_OK && a->release(changed) == ABI_OK);
    counter = std::make_shared<Counter>();
    CHECK(a->invoke("counter", nullptr, 0, collect, &out) == ABI_OK && out.value.type == VALUE_OBJECT);
    auto handle = out.value.handle;
    CHECK(a->set(handle, "n", &v, collect, &out) == ABI_OK && counter->n == 42);
    CHECK(a->invoke_method(handle, "next", nullptr, 0, collect, &out) == ABI_OK && out.value.scalar.integer == 43);
    counter.reset();
    CHECK(a->get(handle, "n", collect, &out) == ABI_OK && out.status == ABI_STALE_HANDLE);
    CHECK(a->release(handle) == ABI_OK && a->release(handle) == ABI_STALE_HANDLE);
    uint64_t borrowed = 0;
    CHECK(a->invoke("point", nullptr, 0, [](void* user, abi_status status, const reflection_value* result, const char*) {
            CHECK(status == ABI_OK && result);
            *static_cast<uint64_t*>(user) = result->handle;
            CHECK(api(ABI_VERSION)->release(result->handle) == ABI_STALE_HANDLE); }, &borrowed) == ABI_OK);
    CHECK(borrowed && a->retain(borrowed, &changed) == ABI_STALE_HANDLE && !changed);
    int calls = 0;
    CHECK(a->invoke("echo", nullptr, 0, [](void* user, abi_status, const reflection_value*, const char*) {
            ++*static_cast<int*>(user);
            throw 1; }, &calls) == ABI_INTERNAL && calls == 1);
    owner.reset();
    CHECK(a->invoke_id({id.registry, id.serial}, nullptr, 0, collect, &out) == ABI_OK && out.status == ABI_NOT_FOUND);
}
