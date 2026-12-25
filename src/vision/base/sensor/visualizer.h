//
// Created by Zero on 2024/9/21.
//

#pragma once

#include "core/stl.h"
#include "math/basic_types.h"
#include "base/node.h"
#include "dsl/dsl.h"
#include "UI/GUI.h"
#include "sensor.h"
#include "base/using.h"

namespace vision {


class Visualizer : public Toolkit, public GUI {
public:
    enum State {
        EOff,
        ERay,
        EGNormal,
        ESFrame,
    };

private:
    State state_{EOff};
    bool show_{false};
    float3 color_{make_float3(1, 0, 0)};
    int width_{0};
    mutable RegistrableCountedBuffer<LineSegment> line_segments_{};
    mutable RegistrableCountedBuffer<float3x4> shading_frames_{};
    mutable RegistrableCountedBuffer<LineSegment> geometry_normals_{};

public:
    Visualizer();
    void init() noexcept;
    void draw(float4 *data) const noexcept;
    void draw_rays(float4 *data) const noexcept;
    void draw_frames(float4 *data) const noexcept;
    void draw_normals(float4 *data) const noexcept;
    void draw_line_segment(LineSegment ls, float3 color, float4 *data) const noexcept;
    LineSegment scaling(LineSegment ls) const noexcept;
    void write(int x, int y, float4 val, float4 *pixel) const noexcept;
    void add_line_segment(const Float3 &p0, const Float3 &p1) noexcept;
    void add_frame(const Interaction &it, const ShadingFrame &shading_frame) noexcept;
    void add_normal(const Interaction &it) noexcept;
    template<typename... Args>
    void condition_add_line_segment(Args &&...args) noexcept {
        $condition_execute {
            add_line_segment(OC_FORWARD(args)...);
        };
    }
    template<typename... Args>
    void condition_add_frame(Args &&...args) noexcept {
        $condition_execute {
            add_frame(OC_FORWARD(args)...);
        };
    }
    template<typename... Args>
    void condition_add_normal(Args &&...args) noexcept {
        $condition_execute {
            add_normal(OC_FORWARD(args)...);
        };
    }
    void clear() noexcept;
    OC_MAKE_MEMBER_GETTER(show, )
    [[nodiscard]] Sensor *sensor() const noexcept;
    [[nodiscard]] uint2 resolution() const noexcept;
    bool render_UI(Widgets *widgets) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
};

}// namespace vision
