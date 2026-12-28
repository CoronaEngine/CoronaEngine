#pragma once

#include "paper_rendering/rendering.h"
#if CORONA_ENABLE_FSR31
#include "paper_rendering/fsr31/fsr31.h"
#endif
#include "base/mgr/pipeline.h"
#include "base/sensor/frame_buffer.h"
#include "vision_camera_state.h"
#include "vision_light_adapter.h"
#include "vision_shared_buffer.h"

#include <algorithm>
#include <cmath>
#include <horizon/core/logging.h>
#include <numbers>
#include <optional>
#include <utility>

namespace Corona::Systems::Vision {

// Each bridge belongs to a single runtime + camera. A pair of published frames
// can therefore share the I-frame without advancing another camera's history.
class VisionPaperPass {
    using Extent = ::vision::papers::Extent;
    using Frame = ::vision::papers::Frame;
    std::unique_ptr<::vision::papers::Atmosphere> atmosphere_;
    std::optional<::vision::papers::MobFGSR> mob_;
#if CORONA_ENABLE_FSR31
    std::optional<::vision::papers::Fsr31> fsr31_;
    bool logged_interpolation_{};
#endif
    HardwareBuffer aerial_, generated_, pending_;
    Extent input_size_{};
    uint64_t frame_{};
    ktm::fvec3 position_{}, direction_{}, up_{};
    float fov_{}, aspect_{}, projection_sign_{};
    float near_{}, far_{};

    [[nodiscard]] bool discontinuity(const CameraDevice& camera) const {
        return fov_ != camera.fov || aspect_ != camera.aspect || projection_sign_ != camera.projection_x_sign ||
               near_ != camera.near_plane || far_ != camera.far_plane ||
               ktm::dot(direction_, ktm::normalize(camera.forward)) < 0.70710678f ||
               ktm::dot(up_, ktm::normalize(camera.world_up)) < 0.70710678f ||
               ktm::length(camera.position - position_) > 10.f;
    }

    static HardwareBuffer pixels(Extent size) {
        return HardwareBuffer::deviceLocal(size.pixels(), 16, HardwareBuffer::Usage::StorageBuffer);
    }

    [[nodiscard]] ::vision::papers::FramePair resolve(::vision::papers::Commands& commands, const Frame& frame,
                                                      const CameraDevice& camera, bool cut, bool paired) {
        using namespace ::vision::papers;
#if CORONA_ENABLE_FSR31
        if (Fsr31::available(frame.size, camera.vision_accumulation)) {
            if (!fsr31_) {
                mob_.reset();
                generated_ = {};
                fsr31_.emplace();
                logged_interpolation_ = false;
                CFW_LOG_INFO("Vision FSR 3.1: upscaling {}x{} -> {}x{}", frame.size.width, frame.size.height,
                             size.width, size.height);
            }
            const Fsr31View view{std::tan(camera.fov * std::numbers::pi_v<float> / 360.f),
                                 camera.aspect, camera.near_plane, camera.far_plane, cut, paired};
            auto output = fsr31_->record(commands, frame, size, view);
            if (output.midpoint && !logged_interpolation_) {
                CFW_LOG_INFO("Vision FSR 3.1: frame generation {}x{}", size.width, size.height);
                logged_interpolation_ = true;
            }
            return output;
        }
        fsr31_.reset();
#endif
        if (!mob_) mob_.emplace();
        FramePair output{mob_->push(commands, frame, size, cut), {}};
        if (paired && mob_->ready()) {
            if (!generated_) {
                generated_ = pixels(size);
                CFW_LOG_INFO("Vision Mob-FGSR: interpolation {}x{} -> {}x{}",
                             frame.size.width, frame.size.height, size.width, size.height);
            }
            mob_->interpolate(commands, generated_);
            output.midpoint = generated_;
        }
        return output;
    }

   public:
    Extent size{};
    HardwareBuffer presented;
    bool has_atmosphere{};

    // Present the midpoint first, then publish the stored real frame on the next tick.
    bool advance(const CameraDevice& camera, uint64_t frame) {
        if (!pending_ || frame != frame_ || discontinuity(camera) || size != Extent{camera.width, camera.height})
            return false;
        presented = std::exchange(pending_, HardwareBuffer{});
        return true;
    }

    void record(::vision::Pipeline& pipeline, const CameraDevice& camera, const EnvironmentDevice& environment,
                bool paired) {
        using namespace ::vision::papers;
        auto* fb = pipeline.frame_buffer();
        const auto resolution = fb->resolution();
        const Extent input{resolution.x, resolution.y};
        const Extent requested{camera.width, camera.height};
        const bool resize = input_size_ != input || size != requested;
        const auto index = pipeline.frame_index();
        const bool cut = resize || index <= 1 || frame_ + 1 != index || discontinuity(camera);
        if (resize) {
            aerial_ = {};
            generated_ = {};
        }
        size = requested;
        input_size_ = input;
        frame_ = index;
        fov_ = camera.fov;
        aspect_ = camera.aspect;
        projection_sign_ = camera.projection_x_sign;
        near_ = camera.near_plane;
        far_ = camera.far_plane;
        position_ = camera.position;
        direction_ = ktm::normalize(camera.forward);
        up_ = ktm::normalize(camera.world_up);

        const auto source = fb->display_source_buffer();
        auto guides = fb->prepare_screen_storage(::vision::FrameBuffer::motion_guides,
                                                 ocarina::make_uint2(1u), sizeof(ocarina::float4));
        Frame frame{input, shared_vision_buffer(source), guides.native()};
        Commands commands;
        has_atmosphere = vision_lighting_mode(environment) == VisionLightingMode::Atmosphere;
        if (has_atmosphere) {
            if (!atmosphere_) {
                atmosphere_ = std::make_unique<Atmosphere>();
                CFW_LOG_INFO("Vision Hillaire atmosphere: multiple scattering");
            }
            if (!aerial_) aerial_ = pixels(input);
            auto light = make_vision_lighting_state(environment);
            // Compose in Corona world coordinates. Undo the Z flip and emitted
            // direction used by the Vision light adapter. One unit = one metre.
            SkyView v;
            v.sun = {-light.sun_direction[0], -light.sun_direction[1], light.sun_direction[2]};
            v.forward = {direction_.x, direction_.y, direction_.z};
            auto right = ktm::normalize(ktm::cross(camera.world_up, direction_));
            v.right = {right.x, right.y, right.z};
            v.tan_half_fov_y = std::tan(camera.fov * std::numbers::pi_v<float> / 360.f);
            v.projection_aspect = camera.aspect * camera.projection_x_sign;
            v.altitude_km = std::max(0.001f, (camera.position.y - environment.floor_y) * v.km_per_unit);
            v.illuminance = light.sky_intensity;
            v.solar_irradiance = Vec3{light.sun_color[0] * light.sun_intensity,
                                      light.sun_color[1] * light.sun_intensity,
                                      light.sun_color[2] * light.sun_intensity};
            atmosphere_->record(commands, {}, v, input, aerial_, &frame);
            frame.color = aerial_;
        }
        auto [real, midpoint] = resolve(commands, frame, camera, cut, paired);
        if (midpoint) {
            presented = std::move(midpoint);
            pending_ = std::move(real);
        } else {
            presented = std::move(real);
            pending_ = {};
        }
        auto& stream = pipeline.stream();
        for (auto& op : commands) stream << std::move(op);
        stream << ocarina::commit();
    }
};

}  // namespace Corona::Systems::Vision
