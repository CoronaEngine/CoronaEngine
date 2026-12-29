#include <nlohmann/json.hpp>
#include <services/reflection/reflection.h>

#include <algorithm>
#include <future>
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {
using namespace Corona::Reflection;

void check(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) throw std::runtime_error("reflection check failed at " + std::to_string(where.line()));
}

}  // namespace

namespace fixtures {
struct Vec3 {
    float x, y, z;
};
struct Transform {
    Vec3 position;
};
enum class Mode : uint8_t { Orbit = 1 };
enum class Offset : int { Low = -512, High = -507 };
enum class Speed : int8_t { Reverse = -2, Forward = 3 };
Speed choose_speed(Speed first, Speed second) { return first == Speed::Reverse ? second : first; }

struct AutoRecord {
    std::vector<std::optional<Vec3>> points;
    std::string label;
    const int version = 1;
};

}  // namespace fixtures

namespace {
using namespace fixtures;

void aggregate_reflection() {
    Registry registry;
    Registration batch{Access::All};
    batch.reflect<AutoRecord>().meta("doc", "inferred");
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto record = registry.find_type("AutoRecord", {Access::Api});
    auto point = registry.find_type("Vec3", {Access::Inspector});
    check(record && record->metadata.contains("doc") && record->fields.size() == 3);
    check(point && point->fields.size() == 3 && point->fields[1].name == "y");
    check(record->fields[0].name == "points" && record->fields[1].name == "label");
    check(registry.find_type(record->fields[0].type)->name == "list<optional<Vec3>>");
    check(!record->fields[2].write);
    Value item = AutoRecord{{Vec3{1, 2, 3}}, "old"};
    record->fields[1].write(item, Value("new"));
    check(record->fields[1].read(item).get<std::string>() == "new");
    check(item.get<AutoRecord>().points.at(0)->y == 2);

    Registration linked{Access::Api};
    linked.reflect<Transform>();
    auto consumer = registry.commit(std::move(linked));
    check(consumer.ok());
    check(registry.find_type("Transform")->fields.at(0).type == point->id);

    Registry other;
    Registration custom{Access::Api};
    custom.reflect<Transform>().value_type<Vec3>("Vector").field("x", &Vec3::x);
    auto mapped = other.commit(std::move(custom));
    check(mapped.ok() && !other.find_type("Vec3"));
    check(other.find_type("Vector")->fields.size() == 1);
    check(!other.find_type("Transform", {Access::Inspector}));

    Registry inferred;
    Registration api{Access::Api};
    api.reflect("positions", +[](const std::map<std::string, std::vector<std::optional<Vec3>>>&) {
        return Transform{};
    }).param("groups");
    api.value_type<Vec3>("Position").field("x", &Vec3::x);
    auto inferred_owner = inferred.commit(std::move(api));
    check(inferred_owner.ok() && !inferred.find_type("Vec3"));
    check(inferred.find_type("Transform")->fields.at(0).type == inferred.find_type("Position")->id);
    check(inferred.find_type("map<string,list<optional<Position>>>") != nullptr);

    Registration invalid{Access::Api};
    invalid.reflect<Vec3>().constructor("bad", +[] { return Transform{}; });
    check(!inferred.commit(std::move(invalid)).ok());

    Registry isolated;
    Registration hidden{Access::Api};
    hidden.reflect<Vec3>().internal();
    auto private_owner = isolated.commit(std::move(hidden));
    check(private_owner.ok() && !isolated.find_type("Vec3", {Access::Api}));
    check(isolated.find_type("Vec3")->fields.front().access == Access::Internal);
}

void registration_lifetime() {
    RegistrationResult owner;
    {
        Registry registry;
        Registration batch;
        batch.function("ping", +[] {});
        owner = registry.commit(std::move(batch));
        check(owner.ok());
        registry.close();
        check(!owner.ok());
    }
    check(!owner.ok());
}

void typed_references() {
    struct Item { int count() const { return 3; } };
    static std::weak_ptr<Item> target;
    auto item = std::make_shared<Item>();
    target = item;
    Registry registry;
    Registration hidden{Access::Api};
    hidden.object_type<Item>("Item").internal();
    hidden.function("lookup", +[] { return target; });
    check(!registry.commit(std::move(hidden)).ok());

    Registration batch{Access::Api};
    batch.object_type<Item>("Item")
        .property("count", &Item::count);
    batch.function("lookup", +[] { return target; });
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto type = registry.find_type("Item");
    check(registry.find_function("lookup")->return_type == type->id);
    auto ref = registry.invoke("lookup", {}).value().get<ObjectRef>();
    check(ref.type_id() == type->id && registry.get(ref, "count").value().get<int>() == 3);
    item.reset();
    check(registry.get(ref, "count").code() == ErrorCode::Object);
}

void dynamic_field() {
    struct Box { Value item; };
    Registry registry;
    Registration batch;
    batch.value_type<Box>("Box").field("item", &Box::item);
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto type = registry.find_type("Box");
    const auto& field = type->fields.front();
    Value box = Box{};
    field.write(box, Value(42));
    check(field.read(box).get<int>() == 42);
    field.write(box, Value{});
    check(field.read(box).is_null());
}

void container_fields() {
    struct Box { std::optional<int> item; };
    Registry registry;
    Registration batch;
    batch.value_type<Box>("Box").field("item", &Box::item);
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto type = registry.find_type("Box");
    const auto& field = type->fields.front();
    Value box = Box{};
    auto payload = registry.find_type(field.type);
    check(payload && payload->kind == TypeKind::Optional);
    check(registry.find_type(payload->underlying_type)->name == "int32");
    field.write(box, Value(std::optional<int>{42}));
    check(field.read(box).get<std::optional<int>>() == 42);
    field.write(box, Value(std::optional<int>{}));
    check(!field.read(box).get<std::optional<int>>());
}

void container_dependencies() {
    Registry registry;
    using Rows = std::vector<std::optional<Vec3>>;
    struct Scene { Rows rows; };
    Registration types{Access::Api};
    types.value_type<Scene>("Scene")
        .field("rows", &Scene::rows);
    types.value_type<Vec3>("Vector")
        .field("x", &Vec3::x);
    auto owner = registry.commit(std::move(types));
    check(owner.ok());
    const CallContext script{Access::Api};
    auto rows = registry.find_type("list<optional<Vector>>", script);
    check(rows && rows->kind == TypeKind::List);
    check(!registry.find_type(rows->id, {Access::Inspector}));
    Registration functions{Access::Api};
    functions.function("rows", +[](const Scene& scene) { return scene.rows; })
        .param("scene");
    auto consumer = registry.commit(std::move(functions));
    check(consumer.ok());
    owner.reset();
    auto fn = registry.find_function("rows", script);
    check(fn && fn->return_type == rows->id);
    auto element = registry.find_type(rows->underlying_type, script);
    check(element && element->kind == TypeKind::Optional);
    check(registry.find_type(element->underlying_type, script)->name == "Vector");
    auto result = registry.invoke(fn->id, {Value(Scene{{Vec3{1, 2, 3}, std::nullopt}})}, script);
    check(result.ok() && result.value().get<Rows>().front()->y == 2);
    consumer.reset();
    check(!registry.find_type(rows->id) && !registry.find_type("Vector"));

    Registration hidden{Access::Api};
    hidden.value_type<Vec3>("Hidden").internal();
    hidden.function("leak", +[] { return Rows{}; });
    check(!registry.commit(std::move(hidden)).ok());
    check(!registry.find_type("Hidden") && !registry.find_type("list<optional<Hidden>>"));
    Registration ambiguous;
    ambiguous.function("nested_null", +[] { return std::optional<std::optional<int>>{}; });
    check(!registry.commit(std::move(ambiguous)).ok());
    check(!registry.find_type("optional<int32>"));
}

void registration() {
    check(std::any_cast<int>(Value(std::any{42}).get<std::any>()) == 42);
    Registry registry;
    Registration batch;
    batch.reflect<Offset, -512, -507>("Offset");
    batch.reflect<&choose_speed>().param("first");
    batch.value_type<Transform>("scene.Transform").field<&Transform::position>();
    batch.value_type<Vec3>("scene.Vec3")
        .field("x", &Vec3::x)
        .field("y", &Vec3::y)
        .field("z", &Vec3::z);
    batch.enumeration<Mode>("scene.Mode").value("Orbit", Mode::Orbit);
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto offsets = registry.find_type("Offset");
    check(offsets && offsets->values.size() == 2 && offsets->values.at("Low").get<Offset>() == Offset::Low);
    auto speeds = registry.find_type("Speed");
    check(speeds && speeds->values.size() == 2 && speeds->values.contains("Reverse") && speeds->values.contains("Forward"));
    auto choose = registry.find_function("choose_speed");
    check(choose && choose->params.size() == 2 && choose->params[0].name == "first" && choose->params[1].name == "arg1");
    check(registry.find_type("scene.Transform")->fields.at(0).name == "position");
    auto snapshot = registry.find_type("scene.Vec3");
    check(snapshot && snapshot->fields.size() == 3);
    check(registry.find_type("scene.Mode")->values.at("Orbit").get<Mode>() == Mode::Orbit);
    check(snapshot->fields.front().read(Value(Vec3{1, 2, 3})).get<float>() == 1);
    Registry outside;
    Registration missing;
    missing.reflect<Offset>();
    check(!outside.commit(std::move(missing)).ok());
    Registration bad;
    bad.value_type<Vec3>("scene.Vec3");
    bad.enumeration<Mode>("scene.Other");
    check(!registry.commit(std::move(bad)).ok());
    check(!registry.find_type("scene.Other"));
    owner.reset();
    check(!registry.find_type("scene.Vec3") && snapshot->fields.size() == 3);
    Registration unknown;
    unknown.value_type<Transform>("t").field("position", &Transform::position);
    check(!registry.commit(std::move(unknown)).ok());
    Registration empty;
    empty.value_type<Vec3>("");
    check(!registry.commit(std::move(empty)).ok());
    check(Registry().find_type("string")->id != registry.find_type("string")->id);
}

void invocation() {
    Registry registry;
    Registration batch{[](DeclarationKind, std::string_view, std::string_view name) {
        return name == "ping" ? Access::Api : Access::Internal;
    }};
    auto ping = +[](const std::string& s) { return "pong: " + s; };
    batch.function("ping", ping).param("message", "hi");
    batch.function("fail", +[] { throw std::runtime_error("broken"); });
    batch.function("short", +[](uint8_t n) noexcept { return n; }).param("n");
    batch.function("as_float", +[](float n) { return n; }).param("n");
    batch.function("nested", [&](const std::vector<Value>&) {
             return registry.invoke(registry.find_function("ping")->id, {}).value();
         },
                   {})
        .on_current_thread();
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto f = registry.find_function("ping");
    check(f && f->params.at(0).name == "message");
    check(f->return_type == registry.find_type("string")->id);
    check(registry.invoke(f->id, {std::nullopt}).value().get<std::string>() == "pong: hi");
    check(!registry.invoke(f->id, {Value(true)}).ok());
    check(!registry.invoke(f->id, {Value{}}).ok());
    check(!registry.invoke(f->id, {"a", "b"}).ok());
    check(!registry.invoke("short", {256}).ok());
    check(!registry.invoke("short", {-1}).ok());
    check(registry.invoke("short", {255.0}).ok());
    check(!registry.invoke("as_float", {16777217}).ok());
    check(registry.invoke("nested", {}).value().get<std::string>() == "pong: hi");
    check(registry.invoke("fail", {}).code() == ErrorCode::Exception);
    check(!std::async(std::launch::async, [&] { return registry.invoke("nested", {}).ok(); }).get());
    CallContext script{Access::Api};
    check(registry.names(script) == std::vector<std::string>{"ping"});
    check(!registry.find_function("fail", script));
    check(!registry.invoke(registry.find_function("fail")->id, {}, script).ok());
    Registration invalid;
    invalid.function("bad", ping).param("s", 1);
    check(!registry.commit(std::move(invalid)).ok());
    owner.reset();
    check(!registry.invoke(f->id, {}).ok());
}

struct Camera {
    float fov = 60;
    Vec3 target{};
    float get_fov() const noexcept { return fov; }
    void set_fov(float x) { fov = x; }
    void wrong(int) {}
    void look_at(const Vec3& x) { target = x; }
};

struct Invalid {
    int value() const { return 0; }
    void set_value(double) {}
};

void member_groups() {
    Registry registry;
    Registration wrong;
    wrong.object_type<Invalid>("Invalid").members<&Invalid::value, &Invalid::set_value>();
    check(!registry.commit(std::move(wrong)).ok());
    Registration ambiguous;
    ambiguous.object_type<Camera>("Camera").members<&Camera::get_fov, &Camera::wrong>().internal();
    check(!registry.commit(std::move(ambiguous)).ok());
}

void objects() {
    Registry registry;
    Registration types;
    types.value_type<Vec3>("scene.Vec3");
    auto types_owner = registry.commit(std::move(types));
    Registration batch;
    batch.object_type<Camera>("scene.Camera")
        .method("look_at", &Camera::look_at)
        .param("target")
        .property("fov", &Camera::get_fov, &Camera::set_fov)
        .meta("unit", "degree")
        .meta("min", 1.0f)
        .meta("max", 179.0f)
        .property("readonly", &Camera::get_fov);
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    types_owner.reset();
    check(registry.find_type("scene.Vec3") != nullptr);
    auto info = registry.find_type("scene.Camera");
    check(info->properties.front().metadata.at("unit").get<std::string>() == "degree");
    auto camera = std::make_shared<Camera>();
    auto ref = registry.observe(std::weak_ptr<Camera>(camera));
    check(registry.set(ref, "fov", Value(75.0f)).ok());
    check(registry.get(ref, "fov").value().get<float>() == 75.0f);
    check(!registry.set(ref, "readonly", Value(1.0f)).ok());
    check(!registry.set(ref, "fov", "bad").ok());
    check(registry.invoke(ref, "look_at", {Value(Vec3{1, 2, 3})}).ok());
    check(camera->target.z == 3);
    check(!Registry().get(ref, "fov").ok());
    camera.reset();
    check(!registry.get(ref, "fov").ok());
    owner.reset();
    check(!registry.find_type("scene.Vec3"));
    Registration bad;
    bad.object_type<Camera>("bad").property("fov", &Camera::get_fov, &Camera::wrong);
    check(!registry.commit(std::move(bad)).ok());
}

void script_surface() {
    Registry registry;
    Registration batch{Access::Api};
    batch.object_type<Camera>("camera").method("private", &Camera::set_fov).param("x").internal()
        .property("internal", &Camera::get_fov).internal()
        .property("public", &Camera::get_fov);
    batch.value_type<Vec3>("vec").field("x", &Vec3::x).field("y", &Vec3::y).internal();
    batch.value_type<Transform>("transform").internal();
    batch.function("id", +[](uint32_t id) -> Value { return id; }).param("id");
    batch.function("echo", [](const std::vector<Value>& args) { return args.back(); }, {{"data", typeid(Data)}}, true);
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    CallContext ctx{Access::Api};
    check(registry.invoke("id", {4294967295.0}, ctx).value().get<uint32_t>() == UINT32_MAX);
    check(!registry.invoke("id", {4294967296.0}, ctx).ok());
    check(!registry.invoke("id", {1.25}, ctx).ok());
    check(registry.invoke("echo", {Data::array(), Value{}}, ctx).value().is_null());
    check(registry.invoke("echo", {"[]"}, ctx).error() == "parameter 'data' expects data");
    check(registry.invoke("echo", {Data::array(), std::nullopt}, ctx).error() == "argument 1 is undefined");
    auto type = registry.find_type("camera", ctx);
    check(type && type->methods.empty() && type->properties.size() == 1);
    check(type->properties.front().name == "public");
    auto vec = registry.find_type(registry.find_type("vec")->id, ctx);
    check(vec && vec->fields.size() == 1 && vec->fields.front().name == "x");
    check(!registry.find_type(registry.find_type("transform")->id, ctx));
    check(!registry.find_type(Registry().find_type("string")->id));
    auto type_names = registry.type_names(ctx);
    check(std::is_sorted(type_names.begin(), type_names.end()));
    check(std::count(type_names.begin(), type_names.end(), "vec") == 1);
    check(std::count(type_names.begin(), type_names.end(), "transform") == 0);
    auto camera = std::make_shared<Camera>();
    auto ref = registry.observe(std::weak_ptr<Camera>(camera));
    check(!registry.invoke(ref, "private", {45}, ctx).ok());
    check(registry.get(ref, "public", ctx).ok());
    check(!registry.get(ref, "internal", ctx).ok());
    owner.reset();
    Registration replace;
    replace.object_type<Camera>("camera").property("public", &Camera::get_fov);
    owner = registry.commit(std::move(replace));
    check(owner.ok() && !registry.get(ref, "public").ok());
}

void invalid_signatures() {
    Registry registry;
    Registration pointer;
    pointer.function("pointer", +[](int*) {}).param("p");
    check(!registry.commit(std::move(pointer)).ok());
    Registration reference;
    reference.function("reference", +[](int& n) -> int& { return n; }).param("n");
    check(!registry.commit(std::move(reference)).ok());
    Registration hidden{Access::Api};
    hidden.value_type<Vec3>("Vec3").internal();
    hidden.function("position", +[] { return Vec3{}; });
    check(!registry.commit(std::move(hidden)).ok());
}

void self_close() {
    Registry registry;
    Registration batch;
    batch.function("stop", [&](const std::vector<Value>&) {
        registry.close();
        return Value::void_result();
    },
                   {});
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    check(registry.invoke("stop", {}).value().is_void());
    check(!registry.invoke("stop", {}).ok());
}
void consumed_builder() {
    Registry registry;
    Registration source;
    source.function("test", +[] {});
    Registration moved(std::move(source));
    source.internal();
    Registration assigned;
    assigned = std::move(moved);
    moved.internal();
    auto owner = registry.commit(std::move(assigned));
    check(owner.ok());
    auto f = registry.find_function("test");
    check(f && f->access == Access::Internal);
    assigned.function("other", +[] {});
    auto other = registry.commit(std::move(assigned));
    check(other.ok());
    Registration invalid;
    invalid.value_type<std::string_view>("view");
    check(!registry.commit(std::move(invalid)).ok());
    Registration pointer;
    pointer.value_type<int*>("pointer");
    check(!registry.commit(std::move(pointer)).ok());
}

void retire_mixed_batch() {
    Registry registry;
    Registration types;
    types.value_type<Vec3>("vec");
    types.value_type<Transform>("transform").field("position", &Transform::position);
    types.object_type<Camera>("camera");
    auto resource = std::shared_ptr<int>(new int(1), [&](int* value) {
        registry.names();
        delete value;
    });
    std::weak_ptr<int> capture = resource;
    types.function("unrelated", [resource](const std::vector<Value>&) { return Value(*resource); }, {});
    resource.reset();
    auto owner = registry.commit(std::move(types));
    Registration functions;
    functions.function("position", +[](Transform t) { return t.position.x; }).param("t");
    auto dependent = registry.commit(std::move(functions));
    check(owner.ok() && dependent.ok());
    auto transform = registry.find_type("transform")->id;
    auto type_names = registry.type_names();
    check(std::count(type_names.begin(), type_names.end(), "transform") == 1);
    owner.reset();
    check(capture.expired());
    check(!registry.find_type("camera"));
    check(registry.find_type("transform") && registry.find_type("vec"));
    check(registry.find_type(transform) != nullptr);
    type_names = registry.type_names();
    check(std::count(type_names.begin(), type_names.end(), "transform") == 1);
    check(registry.invoke("position", {Transform{{1, 2, 3}}}).value().get<float>() == 1);
    dependent.reset();
    check(!registry.find_type("transform") && !registry.find_type("vec"));
    check(!registry.find_type(transform));
}

struct Reentrant {
    Registry* registry;
    explicit Reentrant(Registry& r) : registry(&r) {}
    Reentrant(const Reentrant& x) : registry(x.registry) { registry->names(); }
};

void reentrant_payload() {
    Registry registry;
    Registration batch;
    batch.value_type<Reentrant>("reentrant").meta("copy", Reentrant(registry));
    batch.function("copy", +[](Reentrant) {}).param("x", Reentrant(registry));
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    check(registry.invoke("copy", {}).ok());
}
void shutdown() {
    Registry registry;
    Registration batch;
    std::promise<void> entered, release;
    batch.function("block", [&](const std::vector<Value>&) {
        entered.set_value();
        release.get_future().wait();
        return Value(42);
    },
                   {});
    auto owner = registry.commit(std::move(batch));
    check(owner.ok());
    auto running = std::async(std::launch::async, [&] { return registry.invoke("block", {}); });
    entered.get_future().wait();
    owner.reset();
    check(!registry.invoke("block", {}).ok());
    auto closing = std::async(std::launch::async, [&] { registry.close(); });
    auto state = closing.wait_for(std::chrono::milliseconds(20));
    release.set_value();
    check(state == std::future_status::timeout);
    check(running.get().value().get<int>() == 42);
    closing.get();
}
}  // namespace

int main() try {
    aggregate_reflection();
    registration_lifetime();
    typed_references();
    dynamic_field();
    container_fields();
    container_dependencies();
    registration();
    invocation();
    member_groups();
    objects();
    script_surface();
    invalid_signatures();
    self_close();
    consumed_builder();
    retire_mixed_batch();
    reentrant_payload();
    shutdown();
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
