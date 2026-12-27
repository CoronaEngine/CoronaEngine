#include "base/integral/integrator.h"
#include "base/mgr/pipeline.h"
#include "base/mgr/scene.h"
#include "base/color/spectrum.h"
#include "directl_backend.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace vision {
using namespace ocarina;
namespace native = ::corona::directl_native;

namespace {
template<typename T>
void read_setting(const char *name, T &value) {
    if (const char *s = std::getenv(name); s && *s) value = s;
}

// The public ROR ABI supplies quantized display codes, not scene-linear HDR.
// Invert the transfer function before the engine's Vulkan display pass.
const std::array<float, 256> &linear_values() {
    static const auto values = [] {
        std::array<float, 256> lut{};
        for (size_t i = 0; i < lut.size(); ++i) {
            const float c = static_cast<float>(i) / 255.f;
            lut[i] = c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
        }
        return lut;
    }();
    return values;
}
}  // namespace

class DirectLIntegrator final : public Integrator {
    native::Config config_;
    std::unique_ptr<native::Renderer> backend_;
    mutable native::FrameStats last_{};
    mutable std::string error_;
    mutable std::vector<std::uint8_t> packed_;
    mutable std::vector<float4> linear_;
    mutable double upload_ms_{};

    void initialize(uint2 extent) noexcept {
        if (backend_ && config_.width == extent.x && config_.height == extent.y) return;
        backend_.reset();
        error_.clear();
        config_.width = extent.x;
        config_.height = extent.y;
        try {
            if (frame_buffer().impl_type() != "directl")
                throw std::runtime_error("DirectL requires its interlaced framebuffer");
            backend_ = std::make_unique<native::Renderer>(config_);
            packed_.resize(size_t(extent.x) * extent.y * 4u);
            linear_.resize(size_t(extent.x) * extent.y);
            OC_INFO_FORMAT("Vision DirectL ready: {} {} {}x{}", config_.scene, config_.mode, extent.x, extent.y);
        } catch (const std::exception &e) {
            backend_.reset();
            error_ = e.what();
            OC_WARNING_FORMAT("DirectL initialization failed: {}", error_);
        }
    }

public:
    DirectLIntegrator() = default;
    explicit DirectLIntegrator(const IntegratorDesc &desc) : Integrator(desc) {
        read_setting("CORONA_DIRECTL_BIN", config_.bin_dir);
        read_setting("CORONA_DIRECTL_SCENE", config_.scene);
        read_setting("CORONA_DIRECTL_MODE", config_.mode);
    }
    VS_MAKE_PLUGIN_NAME_FUNC
    // DirectL uses a separate OptiX parameter block, with no Vision DSL uniforms.
    void prepare_data() noexcept override {}
    void prepare() noexcept override { initialize(frame_buffer().resolution()); }
    void update_resolution(uint2 res) noexcept override { initialize(res); }
    void compile() noexcept override {}
    [[nodiscard]] bool jitter_primary_samples() const noexcept override { return false; }
    [[nodiscard]] const char *render_incompatibility() const noexcept override {
        return error_.empty() ? nullptr : error_.c_str();
    }
    [[nodiscard]] Float3 Li(RayState, Float, SampledSpectrum,
                                     const HitContext &, const RenderEnv &) const noexcept override {
        return make_float3(0.f); // Surface integrator API. ROR dispatches the full light field in render().
    }
    [[nodiscard]] DataWrap settings() const override {
        DataWrap result = {{"scene", config_.scene}, {"mode", config_.mode}, {"error", error_},
                           {"views", last_.views}, {"rays", last_.rays}, {"gaussians", last_.gaussians},
                           {"gpu_ms", last_.gpu_ms}, {"readback_ms", last_.readback_ms},
                           {"upload_ms", upload_ms_}};
        if (backend_) {
            const auto p = backend_->default_camera();
            result["camera"] = {{"position", p.position}, {"forward", p.forward},
                                {"up", p.up}, {"fov", p.fov_y_degrees}};
        }
        return result;
    }
    void render() const noexcept override {
        if (!backend_ || !error_.empty()) return;
        reset_gpu_timing();
        try {
            const auto &sensor = scene().sensor();
            const auto m = sensor->host_c2w();
            const auto axis = [&](int i) { return std::array<float, 3>{m[i].x, m[i].y, m[i].z}; };
            const native::Camera pose{axis(3), axis(2), axis(1), sensor->fov_y()};
            last_ = backend_->render(packed_.data(), packed_.size(), &pose);
            if (!last_.rays || !last_.views || !last_.gaussians)
                throw std::runtime_error("DirectL reported an empty render");
            const auto t0 = std::chrono::steady_clock::now();
            const auto &lut = linear_values();
            for (size_t i = 0; i < linear_.size(); ++i) {
                const auto *v = &packed_[i * 4];
                linear_[i] = make_float4(lut[v[0]], lut[v[1]], lut[v[2]], 1.f);
            }
            frame_buffer().rt_buffer().device_buffer().upload_immediately(linear_.data());
            upload_ms_ = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            auto submit = stage_submitter(pipeline()->stream());
            submit(frame_buffer().render_final(frame_index_), &IntegratorStageProfile::render_final_ms);
            increase_frame_index();
        } catch (const std::exception &e) {
            error_ = e.what();
            last_ = {};
            OC_WARNING_FORMAT("DirectL render failed: {}", error_);
        }
    }
};
}  // namespace vision

VS_MAKE_CLASS_CREATOR(vision::DirectLIntegrator)
