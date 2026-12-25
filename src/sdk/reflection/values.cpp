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
    batch.reflect<Transform, SdkReflection>();
    batch.reflect<Aabb, SdkReflection>("Bounds");
    batch.reflect<AssetSummary, SdkReflection>();
    batch.reflect<Pose, SdkReflection>();
    batch.reflect<View, SdkReflection>();
    batch.reflect<Projection, SdkReflection>();
    batch.reflect<EnvironmentDesc, SdkReflection>("Environment");
    batch.reflect<MechanicsState, SdkReflection>();
    batch.reflect<AnimationClipInfo, SdkReflection>();
    batch.reflect<AnimationState, SdkReflection>();
    batch.reflect<MaterialOverride, SdkReflection>("Material");
    batch.reflect<GeometryDesc, SdkReflection>();
    batch.function("geometry_desc", &make_desc<GeometryDesc>);
    batch.reflect<MechanicsDesc, SdkReflection>();
    batch.function("mechanics_desc", &make_desc<MechanicsDesc>);
    batch.reflect<MaterialTexture, SdkReflection>();
    batch.function("material_texture", &make_desc<MaterialTexture>);
    batch.reflect<MaterialSlot, SdkReflection>();
    batch.function("material_slot", &make_desc<MaterialSlot>);
    batch.reflect<PrincipledDesc, SdkReflection>();
    batch.function("principled_desc", &make_desc<PrincipledDesc>);
    batch.reflect<ActorDesc, SdkReflection>();
    batch.function("actor_desc", &make_desc<ActorDesc>);
    batch.reflect<CameraDesc, SdkReflection>();
    batch.function("camera_desc", &make_desc<CameraDesc>);
    batch.function("environment_desc", &make_desc<EnvironmentDesc>);
    batch.reflect<EngineState>();
    batch.reflect<MoveInput, SdkReflection>();
    batch.function("move_input", +[] { return MoveInput{}; });
    batch.reflect<SoundDesc, SdkReflection>();
    batch.function("sound_desc", &make_desc<SoundDesc>);
    batch.reflect<MoveState, SdkReflection>();
    batch.reflect<VisionSettings>();
    batch.reflect<ScreenshotState>();
    batch.reflect<TriggerEvent>();
    batch.reflect<ActorEvent>();
    batch.function("engine.state", &engine_state);
}

}  // namespace Corona::Sdk::SceneReflection
