#include <abi/reflection/api.h>
#include <abi/bindings/reflection_binding.h>
#include <kernel/execution/read_scope.h>
#include <reflection/core/registry.h>

#include <cstdio>
#include <cstdlib>
#include <type_traits>

using namespace Corona::Reflection;
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #condition); \
            std::abort();                                                       \
        }                                                                       \
    } while (0)

namespace fixtures {
struct Point {
    int x;
};
}  // namespace fixtures

namespace {
using fixtures::Point;
struct Counter {
    int n{};
    int read() const { return n; }
    void write(int x) { n = x; }
    int next() { return ++n; }
};
std::shared_ptr<Counter> counter;

// Freeze the required v7 prefix independently of future tail extensions.
struct RequiredApi {
    struct_header header;
    abi_status (ABI_CALL* acquire_snapshot)(const reflection_snapshot**);
    void (ABI_CALL* release_snapshot)(const reflection_snapshot*);
    void (ABI_CALL* release_result)(const reflection_result*);
    abi_status (ABI_CALL* retain)(uint64_t, uint64_t*);
    abi_status (ABI_CALL* release)(uint64_t);
};
static_assert(sizeof(RequiredApi) == offsetof(reflection_api, read_consistent));
#define CHECK_SLOT(slot) static_assert(offsetof(RequiredApi, slot) == offsetof(reflection_api, slot) && \
    std::is_same_v<decltype(RequiredApi::slot), decltype(reflection_api::slot)>)
CHECK_SLOT(header);
CHECK_SLOT(acquire_snapshot);
CHECK_SLOT(release_snapshot);
CHECK_SLOT(release_result);
CHECK_SLOT(retain);
CHECK_SLOT(release);
#undef CHECK_SLOT

void compatibility(const reflection_api& current) {
    namespace Binding = Corona::Abi::Binding;
    auto reject = [](const reflection_api* candidate) {
        try {
            Binding::checked(candidate);
            CHECK(false);
        } catch (const Binding::Error& e) {
            CHECK(e.status == ABI_NOT_READY);
        }
    };
    reject(nullptr);
    auto candidate = current;
    for (auto version : {ABI_VERSION - 1, ABI_VERSION + 1}) {
        CHECK(!api(version));
        candidate.header.version = version;
        reject(&candidate);
    }
    candidate = current;
    candidate.header.size = sizeof(RequiredApi) - 1;
    reject(&candidate);
    for (auto size : {sizeof(RequiredApi), sizeof(RequiredApi) + sizeof(current.read_consistent) - 1}) {
        candidate.header.size = static_cast<uint32_t>(size);
        Binding::Snapshot legacy(candidate);
        CHECK(!legacy.abi.read_consistent && legacy.view);
    }
    candidate = current;
    candidate.header.size += 16;
    CHECK(Binding::copy_api(candidate).read_consistent == current.read_consistent);
    candidate.read_consistent = nullptr;
    CHECK(!Binding::copy_api(candidate).read_consistent);
    auto missing = [&](auto slot) {
        auto incomplete = current;
        incomplete.*slot = nullptr;
        reject(&incomplete);
    };
    missing(&reflection_api::acquire_snapshot);
    missing(&reflection_api::release_snapshot);
    missing(&reflection_api::release_result);
    missing(&reflection_api::retain);
    missing(&reflection_api::release);
}
}  // namespace

int main() try {
    CHECK(!api(1) && !api(2) && !api(3) && !api(4) && !api(ABI_VERSION - 1));
    auto* a = api(ABI_VERSION);
    CHECK(a && a->header.size == sizeof(*a) && a->header.version == ABI_VERSION);
    compatibility(*a);
    using Corona::Kernel::State::ReadScope;
    CHECK(a->read_consistent(nullptr, nullptr) == ABI_INVALID_ARGUMENT);
    CHECK(!ReadScope::current());
    int calls = 0;
    CHECK(a->read_consistent([](void* data) -> abi_status {
        ++*static_cast<int*>(data);
        auto* outer = ReadScope::current();
        CHECK(outer);
        {
            ReadScope inner;
            CHECK(ReadScope::current() == &inner);
        }
        CHECK(ReadScope::current() == outer);
        return ABI_INVALID_ARGUMENT;
    }, &calls) == ABI_INVALID_ARGUMENT);
    CHECK(calls == 1 && !ReadScope::current());
    auto& registry = runtime_registry();
    Registration r{Access::Api};
    r.function("echo", +[](Value x) { return x; }).param("x", 5);
    r.function("private", +[] { return 7; }).internal();
    r.reflect<Point>();
    using Points = std::map<std::string, std::vector<std::optional<Point>>>;
    r.function("points", +[](const Points& groups) { return groups; }).param("groups");
    r.function("point", +[] { return Point{4}; });
    r.object_type<Counter>("Counter").property("n", &Counter::read, &Counter::write).property("readonly", &Counter::read).method("next", &Counter::next);
    r.function("counter", +[] { return runtime_registry().observe(std::weak_ptr(counter)); });
    auto owner = registry.commit(std::move(r));
    CHECK(owner.ok());
    const reflection_snapshot* view = nullptr;
    CHECK(a->acquire_snapshot(&view) == ABI_OK && view->function_count == 4);
    {
        Corona::Abi::Binding::Snapshot indexed(*a);
        for (const auto& fn : indexed.functions()) CHECK(&indexed.global(fn.name) == &fn);
        try {
            indexed.global("unknown");
            CHECK(false);
        } catch (const Corona::Abi::Binding::Error& e) {
            CHECK(e.status == ABI_NOT_FOUND);
        }
    }
    auto find = [](const auto* entries, size_t count, std::string_view name) {
        for (size_t i = 0; i < count; ++i)
            if (entries[i].name == name) return entries + i;
        std::abort();
    };
    auto echo = find(view->functions, view->function_count, "echo");
    auto point = find(view->functions, view->function_count, "point");
    auto make = find(view->functions, view->function_count, "counter");
    auto x = find(view->types, view->type_count, "Point")->fields;
    auto type = find(view->types, view->type_count, "Counter");
    auto n = find(type->properties, type->property_count, "n");
    CHECK(!find(type->properties, type->property_count, "readonly")->set);
    auto next = type->methods;
    const reflection_result* out = nullptr;
    reflection_value v{};
    CHECK(echo->invoke(echo, 0, &v, 1, nullptr) == ABI_INVALID_ARGUMENT);
    CHECK(echo->invoke(echo, 0, &v, 1, &out) == ABI_OK && out->value.type == VALUE_NULL);
    a->release_result(out);
    reflection_value malformed{};
    malformed.type = VALUE_LIST;
    malformed.count = 1;
    CHECK(echo->invoke(echo, 0, &malformed, 1, &out) == ABI_INVALID_ARGUMENT && out->error);
    a->release_result(out);
    malformed.items = &malformed;
    CHECK(echo->invoke(echo, 0, &malformed, 1, &out) == ABI_INVALID_ARGUMENT && out->error);
    a->release_result(out);
    reflection_value keys[2]{}, items[2]{};
    keys[0].type = keys[1].type = VALUE_STRING;
    malformed.type = VALUE_MAP;
    malformed.count = 2;
    malformed.keys = keys;
    malformed.items = items;
    CHECK(echo->invoke(echo, 0, &malformed, 1, &out) == ABI_INVALID_ARGUMENT && out->error);
    a->release_result(out);
    v.type = VALUE_MISSING;
    CHECK(echo->invoke(echo, 0, &v, 1, &out) == ABI_OK && out->value.scalar.integer == 5);
    a->release_result(out);
    CHECK(point->invoke(point, 0, nullptr, 0, &out) == ABI_OK && out->value.type == VALUE_STRUCT);
    auto borrowed = out->value.handle;
    uint64_t original{}, expired{};
    CHECK(a->release(borrowed) == ABI_STALE_HANDLE && a->retain(borrowed, &original) == ABI_OK);
    a->release_result(out);
    CHECK(a->retain(borrowed, &expired) == ABI_STALE_HANDLE && !expired);
    auto points = find(view->functions, view->function_count, "points");
    auto groups = find(view->types, view->type_count, "map<string,list<optional<Point>>>");
    CHECK(groups->kind == REFLECTION_MAP && groups->id.serial == points->return_type.serial);
    auto list = find(view->types, view->type_count, "list<optional<Point>>");
    auto optional = find(view->types, view->type_count, "optional<Point>");
    CHECK(list->kind == REFLECTION_LIST && groups->underlying_type.serial == list->id.serial);
    CHECK(optional->kind == REFLECTION_OPTIONAL && list->underlying_type.serial == optional->id.serial);
    CHECK(optional->underlying_type.serial == x->owner.serial);
    reflection_value rows[2]{}, children[2]{}, group{};
    children[0].type = VALUE_STRUCT;
    children[0].handle = original;
    children[0].type_id = x->owner;
    children[1].type = VALUE_NULL;
    rows[0].type = VALUE_LIST;
    rows[0].count = 2;
    rows[0].items = children;
    rows[1] = rows[0];
    group.type = VALUE_MAP;
    group.keys = keys;
    group.items = rows;
    group.count = 2;
    CHECK(points->invoke(points, 0, &group, 1, &out) == ABI_INVALID_ARGUMENT);
    a->release_result(out);
    group.count = 1;
    CHECK(points->invoke(points, 0, &group, 1, &out) == ABI_OK);
    CHECK(out->value.count == 1 && out->value.items[0].count == 2);
    const auto* values = out->value.items[0].items;
    CHECK(values[0].type == VALUE_STRUCT && values[1].type == VALUE_NULL);
    uint64_t kept{};
    const auto nested = values[0].handle;
    CHECK(a->retain(nested, &kept) == ABI_OK);
    a->release_result(out);
    CHECK(a->retain(nested, &expired) == ABI_STALE_HANDLE);
    CHECK(x->get(x, kept, &out) == ABI_OK && out->value.scalar.integer == 4);
    a->release_result(out);
    CHECK(a->release(kept) == ABI_OK);
    v.type = VALUE_INT;
    v.scalar.integer = 42;
    const reflection_result* changed = nullptr;
    CHECK(x->set(x, original, &v, &changed) == ABI_OK);
    CHECK(x->get(x, changed->value.handle, &out) == ABI_OK && out->value.scalar.integer == 42);
    a->release_result(out);
    a->release_result(changed);
    CHECK(x->get(x, original, &out) == ABI_OK && out->value.scalar.integer == 4);
    a->release_result(out);
    CHECK(n->get(n, original, &out) == ABI_INVALID_ARGUMENT);
    a->release_result(out);
    CHECK(a->release(original) == ABI_OK);
    counter = std::make_shared<Counter>();
    CHECK(make->invoke(make, 0, nullptr, 0, &out) == ABI_OK && out->value.type == VALUE_OBJECT);
    uint64_t handle{};
    CHECK(a->retain(out->value.handle, &handle) == ABI_OK);
    a->release_result(out);
    CHECK(n->set(n, handle, &v, &out) == ABI_OK && counter->n == 42);
    a->release_result(out);
    CHECK(next->invoke(next, handle, nullptr, 0, &out) == ABI_OK && out->value.scalar.integer == 43);
    a->release_result(out);
    counter.reset();
    CHECK(n->get(n, handle, &out) == ABI_STALE_HANDLE);
    a->release_result(out);
    CHECK(a->release(handle) == ABI_OK && a->release(handle) == ABI_STALE_HANDLE);
    owner.reset();
    Registration replacement{Access::Api};
    replacement.function("echo", +[] { return 42; });
    auto second = registry.commit(std::move(replacement));
    CHECK(second.ok() && echo->invoke(echo, 0, nullptr, 0, &out) == ABI_NOT_FOUND);
    a->release_snapshot(view);
    CHECK(out && out->error && *out->error);
    a->release_result(out);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "reflection API test failed: %s\n", e.what());
    return 1;
}
