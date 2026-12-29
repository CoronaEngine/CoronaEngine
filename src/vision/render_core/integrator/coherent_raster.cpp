#include "base/integral/integrator.h"
#include "base/mgr/pipeline.h"
#include "base/mgr/scene.h"
#include "base/sensor/light_field_types.h"
#include "coherent_raster.h"

#include <cmath>
#include <optional>
#include <stdexcept>

namespace vision {
using namespace ocarina;

// An opt-in image integrator. It does not issue triangle rays or consume
// reservoirs. Vision retains ownership of the sensor and presentation stream.
class CoherentRasterIntegrator final : public Integrator {
    fs::path ply_, map_;
    coherent::Options options_;
    coherent::Panel panel_;
    float distance_{}, arc_{}, near_{}, far_{};
    float focal_ratio_{};
    bool parallel_{}, orbit_up_{};
    int view_{-1};
    struct Orbit {
        coherent::Vec3 target, up;
    };
    std::optional<Orbit> orbit_;
    std::unique_ptr<coherent::Renderer> raster_;
    mutable coherent::Stats stats_{};
    mutable std::vector<float> rgb_;
    mutable std::vector<float4> upload_;
    mutable std::string error_;

    static coherent::Vec3 xyz(const float3 &v) { return {v.x, v.y, v.z}; }

    static bool read_vector(const DataWrap &value, coherent::Vec3 &v) {
        if (!value.is_array() || value.size() != 3) return false;
        for (const auto &x : value) if (!x.is_number()) return false;
        v = {value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
        return std::isfinite(coherent::dot(v, v));
    }

    static fs::path resolve(const std::string &name) {
        if (name.empty()) return {};
        return Global::instance().scene_path() / fs::u8path(name);
    }

    static const ILightFieldFrameBuffer *light_field() {
        return dynamic_cast<const ILightFieldFrameBuffer *>(&frame_buffer());
    }

    void configure(uint2 resolution) noexcept {
        raster_.reset();
        error_.clear();
        stats_ = {};
        try {
            panel_.width = resolution.x;
            panel_.height = resolution.y;
            if (auto *lf = light_field()) {
                const auto &lens = lf->lenticular_params();
                if (!(lens.num_views >= 1 && lens.num_views <= 256 && std::floor(lens.num_views) == lens.num_views))
                    throw std::invalid_argument("Invalid light-field view count");
                panel_.views = unsigned(lens.num_views);
                panel_.period = lens.pe;
                panel_.tilt = lens.angle;
                panel_.offset = -lens.offset;
                panel_.reverse = true;
            }
            if (!map_.empty()) panel_.indices = coherent::load_map(map_, panel_);
            if (view_ < -1 || view_ >= int(panel_.views))
                throw std::invalid_argument("Invalid view_index");
            if (ply_.empty()) throw std::invalid_argument("A 3DGS PLY path is required");
            raster_ = std::make_unique<coherent::Renderer>(coherent::load_ply(ply_), panel_, options_);
        } catch (const std::exception &e) {
            error_ = e.what();
            OC_WARNING_FORMAT("CoherentRaster initialization: {}", error_);
        }
    }

    coherent::Rig camera_rig() const {
        const auto &sensor = scene().sensor();
        const auto *lf = light_field();
        const auto transform = lf ? lf->get_current_l2w() : sensor->host_c2w();
        const float focus = lf ? lf->geometry_params().d_f : distance_;
        if (!(focus > 0)) throw std::invalid_argument("Invalid light-field focus distance");
        coherent::Rig rig;
        rig.eye = xyz(transform[3].xyz());
        rig.target = rig.eye + xyz(transform[2].xyz()) * focus;
        rig.up = xyz(transform[1].xyz());
        // Preserve the world-space pivot and the original orbit axis when the
        // controller supplies them. Orthonormalizing the camera matrix loses
        // an oblique axis, and eye + distance * direction can round the pivot.
        if (orbit_ && !lf) {
            rig.target = orbit_->target;
            rig.up = orbit_->up;
        }
        rig.near_z = near_;
        rig.far_z = far_;
        rig.fx_over_fy = focal_ratio_;
        rig.orbit_about_up = orbit_up_;
        rig.parallel = parallel_ || lf != nullptr;
        rig.arc = lf ? lf->geometry_params().array_angle_deg : arc_;
        rig.fov_y = sensor->fov_y();
        if (lf) {
            const auto &geom = lf->geometry_params();
            rig.fov_y = 2.f * std::atan(geom.H_f / (2.f * focus)) * 57.29577951f;
        }
        return rig;
    }

public:
    explicit CoherentRasterIntegrator(const IntegratorDesc &desc)
        : Integrator(desc), ply_(resolve(desc["ply"].as_string(""))),
          map_(resolve(desc["view_map"].as_string(""))),
          distance_(desc["focus_distance"].as_float(3.f)),
          arc_(desc["array_angle_deg"].as_float(53.f)),
          near_(desc["near_plane"].as_float(.15f)), far_(desc["far_plane"].as_float(1e10f)),
          focal_ratio_(desc["fx_over_fy"].as_float(1.f)),
          parallel_(desc["parallel"].as_bool(false)),
          orbit_up_(desc["orbit_about_up"].as_bool(false)) {
        view_ = desc["view_index"].as_int(-1);
        panel_.views = desc["views"].as_uint(71);
        panel_.period = desc["period"].as_float(19.1813f);
        panel_.tilt = desc["tilt"].as_float(.2305f);
        panel_.offset = desc["offset"].as_float(0.f);
        panel_.reverse = desc["reverse"].as_bool(false);
        options_.cluster_size = desc["cluster_size"].as_uint(8);
        options_.remap = desc["remap"].as_bool(true);
        options_.batch_clusters = desc["batch_clusters"].as_uint(0);
        options_.max_pairs = desc["max_pairs"].as_uint(0);
        options_.background = xyz(desc["background"].as_float3(make_float3(0.f)));
    }
    VS_MAKE_PLUGIN_NAME_FUNC

    void prepare() noexcept override { configure(frame_buffer().resolution()); }
    void update_resolution(uint2 res) noexcept override { configure(res); }
    void compile() noexcept override {}
    bool jitter_primary_samples() const noexcept override { return false; }
    Float3 Li(RayState, Float, SampledSpectrum, const HitContext &, const RenderEnv &) const noexcept override {
        return make_float3(0.f);
    }
    const char *render_incompatibility() const noexcept override {
        return error_.empty() ? nullptr : error_.c_str();
    }
    bool set_settings(const DataWrap &overrides) noexcept override {
        if (!overrides.is_object()) return false;
        int index = view_;
        float focus = distance_;
        auto orbit = orbit_;
        for (const auto &[key, value] : overrides.items()) {
            if (key == "view_index" && value.is_number_integer()) {
                const double v = value.get<double>();
                if (v < -1 || v >= panel_.views) return false;
                index = int(v);
            } else if (key == "focus_distance" && value.is_number()) {
                focus = value.get<float>();
                if (!(focus > 0 && std::isfinite(focus))) return false;
            } else if (key == "orbit" && value.is_null()) {
                orbit.reset();
            } else if (key == "orbit" && value.is_object() && !light_field()) {
                Orbit next;
                if (!value.contains("target") || !value.contains("up") ||
                    !read_vector(value.at("target"), next.target) ||
                    !read_vector(value.at("up"), next.up) || coherent::dot(next.up, next.up) < 1e-12f)
                    return false;
                orbit = next;
            } else return false;
        }
        if (index != view_ || focus != distance_ || overrides.contains("orbit")) reset_frame_index();
        orbit_ = orbit;
        view_ = index;
        distance_ = focus;
        return true;
    }
    DataWrap settings() const override {
        return {{"views", panel_.views}, {"cluster_size", options_.cluster_size}, {"remap", options_.remap},
                {"view_index", view_}, {"focus_distance", distance_},
                {"pairs", stats_.pairs}, {"batches", stats_.batches}, {"bands", stats_.bands},
                {"render_ms", stats_.render_ms}, {"device_bytes", stats_.device_bytes}, {"error", error_}};
    }

    void render() const noexcept override {
        reset_gpu_timing();
        auto &fb = frame_buffer();
        if (!raster_ || !error_.empty()) return;
        try {
            const auto cameras = coherent::make_cameras(panel_, camera_rig());
            stats_ = view_ < 0 ? raster_->render(cameras, &rgb_) :
                                 raster_->view(cameras, unsigned(view_), &rgb_);
            const bool expanded = light_field() != nullptr;
            const size_t count = expanded ? rgb_.size() : rgb_.size() / 3;
            if (count != fb.rt_buffer().view().size()) throw std::runtime_error("Mismatched Vision frame size");
            // Host staging keeps CUDA out of the Vulkan runtime ABI. The normal
            // framebuffer takes RGB directly. LightFieldFrameBuffer expects one
            // float4 per subpixel, then selects R, G and B in its encode pass.
            upload_.resize(count);
            if (expanded) {
                for (size_t i = 0; i < count; ++i)
                    upload_[i] = make_float4(rgb_[i], rgb_[i], rgb_[i], 1.f);
            } else {
                for (size_t i = 0; i < count; ++i)
                    upload_[i] = make_float4(rgb_[i * 3], rgb_[i * 3 + 1], rgb_[i * 3 + 2], 1.f);
            }
            auto &stream = pipeline()->stream();
            stream << fb.rt_buffer().view().upload(upload_.data())
                   << fb.post_path_tracing(frame_index_) << fb.render_final(frame_index_);
            increase_frame_index();
        } catch (const std::exception &e) {
            error_ = e.what();
            OC_WARNING_FORMAT("CoherentRaster render: {}", error_);
        }
    }
};
} // namespace vision

VS_MAKE_CLASS_CREATOR(vision::CoherentRasterIntegrator)
