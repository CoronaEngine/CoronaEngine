// SDK 结构体与 JSON 的互转：默认值继承、可选字段、枚举校验。

#include "sdk_schema.h"

#include <CoronaEngine.h>

#include <cstdio>
#include <string>

namespace fixtures {
struct Payload {
    Corona::Sdk::CoronaHeader header;
    std::optional<std::string> label;
    std::vector<Corona::Sdk::Transform> poses;
};
}  // namespace fixtures

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using Corona::Sdk::Bridge::actor_desc_from;
using Corona::Sdk::Bridge::Json;
using Corona::Sdk::Bridge::material_from;
using Corona::Sdk::Bridge::to_json;
using Corona::Sdk::Bridge::transform_from;

void test_transform_roundtrip() {
    Corona::Sdk::Transform transform{};
    transform.position = ktm::fvec3{1.0f, 2.0f, 3.0f};
    transform.rotation.yaw = 1.5f;
    transform.scale = ktm::fvec3{2.0f, 2.0f, 2.0f};

    const Json json = to_json(transform);
    CHECK(json["position"].size() == 3);
    CHECK(json["rotation"]["yaw"].get<float>() == 1.5f);

    const auto restored = transform_from(json);
    CHECK(restored.position.x == 1.0f);
    CHECK(restored.rotation.yaw == 1.5f);
    CHECK(restored.scale.z == 2.0f);
}

void test_transform_defaults() {
    // 只给 position，其余保持 Transform 的默认值。
    const auto transform = transform_from(Json{{"position", Json::array({4.0f, 5.0f, 6.0f})}});
    CHECK(transform.position.y == 5.0f);
    CHECK(transform.scale.x == 1.0f);
    CHECK(transform.rotation.pitch == 0.0f);
}

void test_actor_desc_defaults() {
    Corona::Sdk::ActorDesc baseline{};
    corona_actor_desc_default(&baseline);

    const auto actor = actor_desc_from(Json{{"name", "box"}});
    CHECK(actor.name == "box");
    CHECK(actor.visible == baseline.visible);
    CHECK(!actor.geometry.has_value());
    CHECK(actor.transform.scale.x == 1.0f);
}

void test_actor_desc_nested() {
    const Json json = Json::parse(R"({
        "name": "wolf",
        "visible": false,
        "transform": {"position": [1, 2, 3], "rotation": {"yaw": 0.5}},
        "geometry": {"model": "wolf.fbx", "scale": 2.0},
        "mechanics": {"body": "static", "mass": 3.0},
        "materials": [{"name": "*", "roughness": 0.25, "base_color": [1, 0, 0, 1]}]
    })");

    const auto actor = actor_desc_from(json);
    CHECK(actor.name == "wolf");
    CHECK(!actor.visible);
    CHECK(actor.transform.position.z == 3.0f);
    CHECK(actor.geometry.has_value());
    CHECK(actor.geometry->model == "wolf.fbx");
    CHECK(actor.geometry->scale == 2.0f);
    CHECK(actor.mechanics.has_value());
    CHECK(actor.mechanics->body == Corona::Sdk::BodyType::Static);
    CHECK(actor.materials.size() == 1);
    CHECK(actor.materials[0].roughness.has_value());
    CHECK(actor.materials[0].roughness.value() == 0.25f);
    CHECK(!actor.materials[0].metallic.has_value());  // 缺省 = 继承模型
}

void test_material_texture_mapping() {
    Json input = Json::parse(R"({"appearance": {
        "base_color": {"texture": {"resource_id": 17, "uv": [20,0,0.25,0,80,-1,0,0,1],
                                   "wrap": "mirror", "filter": "nearest"}},
        "normal": {"path": "normal.png"}
    }})");
    const Json encoded = to_json(actor_desc_from(input))["appearance"];
    const auto& texture = encoded.at("base_color").at("texture");
    CHECK(texture.at("resource_id") == 17);
    CHECK(texture.at("uv") == input["appearance"]["base_color"]["texture"]["uv"]);
    CHECK(texture.at("wrap") == "mirror");
    CHECK(texture.at("filter") == "nearest");
    const auto& normal = encoded.at("normal");
    CHECK(normal.at("uv") == Json::array({1,0,0,0,1,0,0,0,1}));
    CHECK(normal.at("wrap") == "repeat");
    CHECK(normal.at("filter") == "bilinear");

    for (const auto& invalid : {Json::array({1,2}), Json::array({1,0,0,0,true,0,0,0,1}),
                                Json::array({1,0,0,0,1e80,0,0,0,1})}) {
        input["appearance"]["normal"]["uv"] = invalid;
        bool threw = false;
        try {
            (void)actor_desc_from(input);
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }
}

void test_inferred_payload() {
    // This type has no registration, custom serializer or field list.
    const auto input = Json::parse(R"({"label":"walk","poses":[{"rotation":{"yaw":1.25}}]})");
    auto value = Corona::Sdk::Bridge::decode_json<fixtures::Payload>(input);
    CHECK(value.label == "walk");
    CHECK(value.poses.size() == 1 && value.poses[0].rotation.yaw == 1.25f);
    value.label.reset();
    const auto encoded = Corona::Sdk::Bridge::encode_json(value);
    CHECK(encoded.size() == 1 && encoded.contains("poses"));
    CHECK(encoded.at("poses").at(0).at("rotation").at("yaw") == 1.25f);
}

void test_aggregate_fields() {
    const auto input = Json::parse(R"({
        "header":{"size":1}, "mechanics":{"lock_linear":[true,false,true],
        "lock_angular":[false,true]}, "geometry":{"model":"sample"}
    })");
    const auto desc = actor_desc_from(input);
    Corona::Sdk::ActorDesc baseline{};
    corona_actor_desc_default(&baseline);
    CHECK(desc.header.size == baseline.header.size);
    CHECK(desc.mechanics && desc.mechanics->lock_linear[2]);
    CHECK(desc.mechanics && desc.mechanics->lock_angular[1] && !desc.mechanics->lock_angular[2]);
    const auto encoded = to_json(desc);
    CHECK(!encoded.contains("header"));
    CHECK(!encoded.at("geometry").contains("header"));
    CHECK(!encoded.at("mechanics").contains("header"));
    CHECK(encoded.at("mechanics").at("lock_linear") == Json::array({true, false, true}));
    CHECK(!encoded.contains("appearance"));
}

void test_invalid_body() {
    bool threw = false;
    try {
        (void)actor_desc_from(Json{{"mechanics", Json{{"body", "solid"}}}});
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

void test_material_partial() {
    const auto material = material_from(Json{{"index", 2}, {"metallic", 0.9}});
    CHECK(material.index.has_value());
    CHECK(material.index.value() == 2u);
    CHECK(material.metallic.value() == 0.9f);
    CHECK(material.name == "*");
    CHECK(!material.roughness.has_value());
}

}  // namespace

int main() {
    test_transform_roundtrip();
    test_transform_defaults();
    test_actor_desc_defaults();
    test_actor_desc_nested();
    test_material_texture_mapping();
    test_inferred_payload();
    test_aggregate_fields();
    test_invalid_body();
    test_material_partial();

    if (g_failures == 0) {
        std::printf("SdkBridgeJsonTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
