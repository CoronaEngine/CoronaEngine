#include "viewer.h"
#include "base/import/project_desc.h"
#include "base/integral/integrator.h"
#include "base/mgr/global.h"
#include "base/mgr/pipeline.h"
#include "base/mgr/scene.h"
#include "base/sensor/frame_buffer.h"
#include "math/transform.h"

#include <cmath>
#include <memory>
#include <string>
#include <stdexcept>

namespace vision::coherent::app {
namespace {

std::string absolute_utf8(const std::filesystem::path &path) {
    if (path.empty()) return {};
    const auto bytes = std::filesystem::absolute(path).u8string();
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

class VisionDriver {
    ocarina::Device device_;
    ocarina::SP<Pipeline> pipeline_;
    std::vector<ocarina::float4> pixels_;

    void check() const {
        if (const auto *why = pipeline_->renderer().integrator()->render_incompatibility())
            throw std::runtime_error(why);
    }

public:
    VisionDriver(const std::filesystem::path &ply, const std::filesystem::path &map,
                 const Panel &p, const Rig &r, const Options &o) {
        Global::instance().set_device(&device_);
        ProjectDesc desc;
        auto pipeline = DataWrap::object();
        pipeline["param"]["frame_buffer"] = {
            {"type", "normal"}, {"param", {{"accumulation", false}, {"resolution", {p.width, p.height}}}}};
        const DataWrap integrator = {
            {"type", "coherent_raster"},
            {"param", {{"ply", absolute_utf8(ply)}, {"view_map", absolute_utf8(map)},
                       {"views", p.views}, {"tilt", p.tilt}, {"offset", p.offset},
                       {"period", p.period}, {"reverse", p.reverse}, {"array_angle_deg", r.arc},
                       {"near_plane", r.near_z}, {"far_plane", r.far_z}, {"fx_over_fy", r.fx_over_fy},
                       {"parallel", r.parallel}, {"orbit_about_up", r.orbit_about_up},
                       {"cluster_size", o.cluster_size}, {"remap", o.remap},
                       {"batch_clusters", o.batch_clusters}, {"max_pairs", o.max_pairs},
                       {"background", {o.background.x, o.background.y, o.background.z}}}}};
        auto camera = DataWrap::object();
        camera["param"]["fov_y"] = r.fov_y;
        const auto empty = DataWrap::object();
        desc.scene_desc.init_medium_descs(empty);
        desc.scene_desc.sensor_desc.init(camera);
        desc.scene_desc.sensor_desc.medium.name = desc.scene_desc.mediums_desc.global;
        desc.renderer_desc.integrator_desc.init(integrator);
        desc.renderer_desc.light_sampler_desc.init(empty);
        desc.renderer_desc.spectrum_desc.init(empty);
        desc.renderer_desc.sampler_desc.init(empty);
        desc.renderer_desc.render_setting.init(empty);
        desc.output_desc.init(DataWrap{{"spp", 0}});
        desc.pipeline_desc.init(pipeline);
        pipeline_ = Node::create_shared<Pipeline>(desc.pipeline_desc);
        pipeline_->init_project(desc);
        pipeline_->init();
        pipeline_->prepare();
        check();
        pipeline_->frame_buffer()->prepare_view_texture();
        if (pipeline_->pixel_num() != size_t(p.width) * p.height)
            throw std::runtime_error("Unexpected Vision output size");
        pixels_.resize(pipeline_->pixel_num());
    }

    Stats frame(const Rig &rig, bool interlaced, unsigned index, std::vector<float> &rgb) {
        const auto camera = make_cameras(Panel{1, 1, 1}, rig).front();
        auto transform = ocarina::make_float4x4(1.f);
        const auto column = [](Vec3 v, float w) { return ocarina::make_float4(v.x, v.y, v.z, w); };
        transform[0] = column(camera.right, 0);
        transform[1] = column(camera.down * -1.f, 0);
        transform[2] = column(camera.forward, 0);
        transform[3] = column(rig.eye, 1);
        const auto &sensor = pipeline_->scene().sensor();
        const auto projection = ocarina::transform::perspective<H>(rig.fov_y, rig.near_z, rig.far_z);
        (void)sensor->set_external_camera(transform, projection, pipeline_->resolution(),
                                          rig.fov_y, rig.near_z, rig.far_z);
        sensor->update_device_data();
        const auto &integrator = pipeline_->renderer().integrator();
        const auto delta = rig.target - rig.eye;
        const DataWrap orbit = {{"target", {rig.target.x, rig.target.y, rig.target.z}},
                                {"up", {rig.up.x, rig.up.y, rig.up.z}}};
        if (!integrator->set_settings({{"orbit", orbit}, {"focus_distance", std::sqrt(dot(delta, delta))},
                                       {"view_index", interlaced ? -1 : int(index)}}))
            throw std::runtime_error("Could not set Vision view or focus");
        pipeline_->display_linear(0.016);
        check();
        pipeline_->stream() << pipeline_->frame_buffer()->display_source_buffer().download(pixels_.data())
                            << ocarina::synchronize() << ocarina::commit();
        rgb.resize(pixels_.size() * 3);
        for (size_t i = 0; i < pixels_.size(); ++i) {
            rgb[3 * i] = pixels_[i].x;
            rgb[3 * i + 1] = pixels_[i].y;
            rgb[3 * i + 2] = pixels_[i].z;
        }
        const auto meta = integrator->settings();
        Stats result;
        result.render_ms = meta.at("render_ms").get<double>();
        result.pairs = meta.at("pairs").get<uint64_t>();
        return result;
    }
};
} // namespace

Draw vision_driver(const std::filesystem::path &ply, const std::filesystem::path &map,
                   const Panel &panel, const Rig &rig, const Options &options) {
    auto driver = std::make_shared<VisionDriver>(ply, map, panel, rig, options);
    return [driver](const Rig &r, bool interlaced, unsigned index, std::vector<float> &out) {
        return driver->frame(r, interlaced, index, out);
    };
}

} // namespace vision::coherent::app
