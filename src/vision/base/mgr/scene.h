//
// Created by Z on 2025/11/29.
//

#pragma once

#include "base/import/project_desc.h"
#include "global.h"
#include "base/sensor/sensor.h"
#include "base/shape.h"
#include "base/illumination/lightsampler.h"
#include "base/scattering/material.h"
#include "base/scattering/medium.h"
#include "registries.h"
#include "geometry.h"
#include "base/using.h"
#include "image_pool.h"
#include <cstdint>
#include <functional>
#include <optional>

namespace vision {

class LightManager : public DirtyTrackable {
protected:
    TrackedPolymorphic<TLight> lights_{};
    TEnvironment env_light_{};

public:
    LightManager() = default;
    OC_MAKE_MEMBER_GETTER(lights, &)
    VS_TRACK_CHANGES(DirtyTrackable, lights_)
    void init(const vector<LightDesc> &light_descs) noexcept;
    void add_light(TLight light) noexcept;
    void remove_light(TLight light) noexcept;
    [[nodiscard]] const Environment *env_light() const noexcept { return env_light_.get(); }
    [[nodiscard]] Environment *env_light() noexcept { return env_light_.get(); }
    [[nodiscard]] uint env_index() const noexcept { return env_light()->index(); }
    void upload_immediately() noexcept;
    [[nodiscard]] CommandBatch upload(bool async = true) noexcept;
    void tidy_up() noexcept;

    template<typename Func>
    void for_each(Func &&func) noexcept {
        if constexpr (std::invocable<Func, TLight>) {
            for (TLight light : lights()) {
                func(light);
            }
        } else {
            uint i = 0u;
            for (TLight light : lights()) {
                func(light, i++);
            }
        }
    }

    template<typename Func>
    void for_each(Func &&func) const noexcept {
        if constexpr (std::invocable<Func, SP<const Light>>) {
            for (const TLight &light : lights()) {
                func(light);
            }
        } else {
            uint i = 0u;
            for (const TLight &light : lights()) {
                func(light, i++);
            }
        }
    }
};

class SceneData {
private:
    Geometry geometry_;
    ImagePool image_pool_;
    Box3f aabb_;
    SP<Material> black_body_{};
    LightManager light_manager_{};
    MaterialRegistry material_registry_{};
    MediumRegistry medium_registry_{};
    vector<SP<ShapeGroup>> groups_;
    vector<SP<ShapeInstance>> instances_;
    float min_radius_{};
    // A motion envelope belongs to the shared scene, like the light table.
    // It never replaces the AABBs used by geometry or tracing.
    std::optional<float4> motion_sphere_;
    bool initialized_{false};

    friend class Scene;
};

class Scene : public DirtyTrackable {
private:
    SP<SceneData> data_{make_shared<SceneData>()};
    TrackedPolymorphic<TSensor> sensors_{};
    TSensor *sensor_override_{nullptr};
    friend class Pipeline;

    bool retain_motion_sphere(float3 center, float radius) noexcept;

public:
    Scene() = default;
    explicit Scene(SP<SceneData> data) { bind_shared_data(ocarina::move(data)); }
    void bind_shared_data(SP<SceneData> data) noexcept {
        data_ = data ? ocarina::move(data) : make_shared<SceneData>();
        sensor_override_ = nullptr;
    }
    [[nodiscard]] SP<SceneData> shared_data() noexcept { return data_; }
    [[nodiscard]] SP<const SceneData> shared_data() const noexcept { return data_; }
    [[nodiscard]] std::uintptr_t shared_data_identity() const noexcept {
        return reinterpret_cast<std::uintptr_t>(data_.get());
    }
    [[nodiscard]] bool is_initialized() const noexcept { return data_->initialized_; }
    void init(const SceneDesc &scene_desc);
    void set_min_radius(float min_radius) noexcept {
        if (data_->min_radius_ != min_radius) data_->motion_sphere_.reset();
        data_->min_radius_ = min_radius;
    }
    void prepare() noexcept;
    VS_TRACK_CHANGES(DirtyTrackable, sensors_, data_->light_manager_, data_->material_registry_, data_->medium_registry_)

    void update_resolution(uint2 res) noexcept { sensor()->update_resolution(res); }

    // Sensor access
    [[nodiscard]] TSensor &sensor() noexcept {
        return sensor_override_ != nullptr ? *sensor_override_ : sensors_.front();
    }
    [[nodiscard]] const TSensor &sensor() const noexcept {
        return sensor_override_ != nullptr ? *sensor_override_ : sensors_.front();
    }
    void set_sensor_override(TSensor *sensor) noexcept { sensor_override_ = sensor; }

    // Geometry
    [[nodiscard]] Geometry &geometry() noexcept { return data_->geometry_; }
    [[nodiscard]] const Geometry &geometry() const noexcept { return data_->geometry_; }
    [[nodiscard]] ImagePool &image_pool() noexcept { return data_->image_pool_; }
    [[nodiscard]] const ImagePool &image_pool() const noexcept { return data_->image_pool_; }
    void bind_geometry_gpu_resource(SP<GeometryGpuResource> resource) noexcept;
    void update_geometry_instances() noexcept { data_->geometry_.update_instances(data_->instances_); }

    // Shapes
    [[nodiscard]] vector<SP<ShapeGroup>> &groups() noexcept { return data_->groups_; }
    [[nodiscard]] const vector<SP<ShapeGroup>> &groups() const noexcept { return data_->groups_; }
    [[nodiscard]] vector<SP<ShapeInstance>> &instances() noexcept { return data_->instances_; }
    [[nodiscard]] const vector<SP<ShapeInstance>> &instances() const noexcept { return data_->instances_; }
    void load_shapes(const vector<ShapeDesc> &descs);
    void add_shape(const SP<ShapeGroup> &group, ShapeDesc desc = {});
    // Batch callers defer the union until Pipeline commits the geometry update.
    void remove_shape(uint group_index, bool defer_world_bounds = false) noexcept;
    void clear_shapes() noexcept;

    // Materials
    [[nodiscard]] const auto &material_registry() const noexcept { return data_->material_registry_; }
    [[nodiscard]] auto &material_registry() noexcept { return data_->material_registry_; }
    [[nodiscard]] const auto &materials() const noexcept { return material_registry().elements(); }
    [[nodiscard]] auto &materials() noexcept { return material_registry().elements(); }
    void add_material(SP<Material> material) noexcept;
    void load_materials(const vector<MaterialDesc> &material_descs);
    void prepare_materials();
    [[nodiscard]] SP<Material> obtain_black_body() noexcept;

    // Mediums
    [[nodiscard]] const auto &medium_registry() const noexcept { return data_->medium_registry_; }
    [[nodiscard]] auto &medium_registry() noexcept { return data_->medium_registry_; }
    [[nodiscard]] const auto &mediums() const noexcept { return data_->medium_registry_.elements(); }
    [[nodiscard]] auto &mediums() noexcept { return data_->medium_registry_.elements(); }
    [[nodiscard]] bool process_mediums() const noexcept { return data_->medium_registry_.process_mediums(); }
    void load_mediums(const MediumsDesc &desc);

    // Lights
    [[nodiscard]] LightManager &light_manager() noexcept { return data_->light_manager_; }
    [[nodiscard]] const LightManager &light_manager() const noexcept { return data_->light_manager_; }
    void add_light(TLight light) noexcept;
    TLight load_light(const LightDesc &desc) noexcept;

    // Instances
    void register_instance_meshes() noexcept;
    void fill_instances();
    [[nodiscard]] ShapeInstance *get_instance(uint id) noexcept { return data_->instances_[id].get(); }
    [[nodiscard]] const ShapeInstance *get_instance(uint id) const noexcept { return data_->instances_[id].get(); }

    // World bounds
    bool recompute_world_bounds() noexcept;
    [[nodiscard]] float3 world_center() const noexcept {
        if (data_->motion_sphere_) return data_->motion_sphere_->xyz();
        return data_->aabb_.empty() ? make_float3(0.f) : data_->aabb_.center();
    }
    [[nodiscard]] float world_radius() const noexcept {
        if (data_->motion_sphere_) return data_->motion_sphere_->w;
        return ocarina::max(data_->aabb_.empty() ? 0.f : data_->aabb_.radius(), data_->min_radius_);
    }
    [[nodiscard]] float world_diameter() const noexcept { return world_radius() * 2; }

    void tidy_up() noexcept;
};

}// namespace vision
