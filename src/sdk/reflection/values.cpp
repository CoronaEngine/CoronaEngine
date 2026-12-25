#include "objects.h"
#include "values.h"

#include <services/reflection/reflection.h>

namespace Corona::Sdk::SceneReflection {
// Apply conversions by storage type. No per-structure field lists are needed.
struct SdkReflection : SdkFields {
    using AggregateFields::read;
    using AggregateFields::write;

    static double read(float v) { return v; }
    static void write(float& dest, double v) { dest = component(v); }
    static Vec3 read(const ktm::fvec3& v) { return {v.x, v.y, v.z}; }
    static void write(ktm::fvec3& dest, const Vec3& v) { dest = v.native(); }
    static Rotation read(const EulerRadians& r) { return {r.pitch, r.yaw, r.roll}; }
    static void write(EulerRadians& dest, const Rotation& r) { dest = r.native(); }
    static Color read(const Color4& c) { return {c.r, c.g, c.b, c.a}; }
    static void write(Color4& dest, const Color& c) {
        dest = {component(c.r), component(c.g), component(c.b), component(c.a)};
    }
    static std::vector<double> read(const std::array<float, 9>& uv) {
        return {uv.begin(), uv.end()};
    }
    static void write(std::array<float, 9>& uv, const std::vector<double>& values) {
        if (values.size() != uv.size()) throw std::invalid_argument("expected nine UV coefficients");
        std::transform(values.begin(), values.end(), uv.begin(), component);
    }
    static std::vector<bool> read(const std::array<bool, 3>& axes) {
        return std::vector<bool>(axes.begin(), axes.end());
    }
    static void write(std::array<bool, 3>& axes, const std::vector<bool>& values) {
        if (values.size() != axes.size()) throw std::invalid_argument("expected three axis flags");
        std::copy(values.begin(), values.end(), axes.begin());
    }
    template <class T>
    static auto read(const std::optional<T>& value) {
        std::optional<std::remove_cvref_t<decltype(read(*value))>> result;
        if (value) result.emplace(read(*value));
        return result;
    }
    template <class T, class Wire>
        requires (!std::is_same_v<T, Wire>)
    static void write(std::optional<T>& dest, const std::optional<Wire>& value) {
        if (value) write(dest.emplace(), *value);
        else dest.reset();
    }
};

template <class T>
static void descriptor(Reflection::Registration& batch, const char* name) {
    batch.reflect<T, SdkReflection>().constructor(name, &make_desc<T>);
}

void register_sdk_values(Reflection::Registration& batch) {
    batch.enumeration<AssetState>("AssetState")
        .value("Queued", AssetState::Queued)
        .value("Loading", AssetState::Loading)
        .value("Ready", AssetState::Ready)
        .value("Failed", AssetState::Failed);
    batch.enumeration<BodyType>("BodyType")
        .value("Static", BodyType::Static)
        .value("Dynamic", BodyType::Dynamic)
        .value("Phantom", BodyType::Phantom)
        .value("Kinematic", BodyType::Kinematic);
    batch.enumeration<Status>("Status")
        .value("Ok", Status::Ok)
        .value("InvalidArgument", Status::InvalidArgument)
        .value("WrongThread", Status::WrongThread)
        .value("StaleHandle", Status::StaleHandle)
        .value("NotFound", Status::NotFound)
        .value("Unsupported", Status::Unsupported)
        .value("IoError", Status::IoError)
        .value("OutOfMemory", Status::OutOfMemory)
        .value("ShuttingDown", Status::ShuttingDown)
        .value("Internal", Status::Internal)
        .value("NotReady", Status::NotReady);
    batch.reflect<Transform, SdkReflection>()
        .constructor("transform", +[](Vec3 position, Rotation rotation, Vec3 scale) {
            return Transform{position.native(), rotation.native(), scale.native()};
        }).param("position", Vec3{}).param("rotation", Rotation{}).param("scale", Vec3{1, 1, 1});
    batch.reflect<Aabb, SdkReflection>("Bounds");
    batch.reflect<AssetSummary, SdkReflection>();
    batch.reflect<Pose, SdkReflection>();
    batch.reflect<View, SdkReflection>();
    batch.reflect<Projection, SdkReflection>();
    batch.reflect<EnvironmentDesc, SdkReflection>("Environment")
        .constructor("environment_desc", &make_desc<EnvironmentDesc>);
    batch.reflect<MechanicsState, SdkReflection>();
    batch.reflect<AnimationClipInfo, SdkReflection>();
    batch.reflect<AnimationState, SdkReflection>();
    batch.reflect<MaterialOverride, SdkReflection>("Material")
        .constructor("material", +[](const std::string& name) {
            MaterialOverride value;
            value.name = name;
            return value;
        }).param("name", "*");
    descriptor<GeometryDesc>(batch, "geometry_desc");
    descriptor<MechanicsDesc>(batch, "mechanics_desc");
    descriptor<MaterialTexture>(batch, "material_texture");
    descriptor<MaterialSlot>(batch, "material_slot");
    descriptor<PrincipledDesc>(batch, "principled_desc");
    descriptor<ActorDesc>(batch, "actor_desc");
    descriptor<CameraDesc>(batch, "camera_desc");
    descriptor<MoveInput>(batch, "move_input");
    descriptor<SoundDesc>(batch, "sound_desc");
    batch.reflect<MoveState, SdkReflection>();
    batch.reflect("engine.state", &engine_state);
}

}  // namespace Corona::Sdk::SceneReflection
