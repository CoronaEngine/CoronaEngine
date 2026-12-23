#pragma once

#include "../support/vision_test_scene.h"

namespace Corona::Tests {

// The diffuse receiver cannot bounce light back on its own. Tests add a
// second surface behind the camera when they need indirect illumination.
inline vision::DataWrap restir_test_scene(bool direct, bool reuse = false) {
    auto scene = vision::DataWrap::parse(R"({
      "scene": {
        "camera": {"type":"thin_lens", "param": {
          "fov_y":45, "lens_radius":0,
          "filter":{"type":"box"},
          "transform":{"type":"look_at", "param": {
            "position":[0,0,0], "target_pos":[0,0,-1], "up":[0,1,0]
          }}
        }},
        "materials":[{"type":"principled_bsdf","name":"receiver","param":{"color":[0.8,0.8,0.8],"subsurface_weight":0,"roughness":1,"spec_tint":[0,0,0]}}],
        "shapes":[{"type":"model", "param": {
          "fn":"receiver.obj", "material":"receiver", "normalize_to_unit_bounds":false
        }}],
        "lights":[{"type":"spherical", "param": {
          "color":{"channels":"xyz", "node":{"type":"number", "param":{"value":[1,1,1]}}},
          "scale":1
        }}]
      },
      "render": {
        "sampler":{"type":"independent", "param":{"spp":1}},
        "light_sampler":{"type":"uniform"},
        "integrator":{"type":"rt", "param": {
          "max_depth":3, "min_depth":3,
          "direct": {
            "M_light":8, "M_bsdf":1,
            "temporal":{"open":false}, "spatial":{"open":false}
          },
          "indirect": {
            "temporal":{"open":false}, "spatial":{"open":false}
          }
        }}
      },
      "pipeline":{"type":"fixed", "param": {
        "frame_buffer":{"type":"normal", "param":{"resolution":[16,16]}}
      }},
      "output":{"spp":0, "save_exit":false, "denoise":false, "fn":"unused.exr"}
    })");
    // The rt integrator owns its DI/GI ScreenBuffers, rather than publishing
    // them in FrameBuffer::direct_lighting()/indirect_lighting(). Its public
    // scene switches select exactly one channel in the production combine pass.
    auto& parameters = scene["render"]["integrator"]["param"];
    parameters["direct"]["open"] = direct;
    parameters["direct"]["max_recursion"] = 1u;
    parameters["indirect"]["open"] = !direct;
    parameters["indirect"]["temporal"]["open"] = reuse;
    parameters["indirect"]["spatial"]["open"] = reuse;
    return scene;
}

} // namespace Corona::Tests
