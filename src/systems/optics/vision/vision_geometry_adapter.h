#pragma once

// Vision geometry adapter - converts CoronaEngine scene geometry (CPU mesh data,
// transforms, per-mesh materials) into Vision ShapeGroup / ShapeInstance objects
// and adds them to the Vision scene.

#include "math/basic_types.h"
#include "../material_source.h"
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>
#include <nlohmann/json_fwd.hpp>

// Forward declarations
namespace vision {
class Scene;
class Mesh;
}  // namespace vision

namespace Corona {
struct MeshMaterialDevice;
}

namespace Corona::Systems::Vision {

ocarina::float4x4 skinning_matrix_to_vision(const std::array<float, 16>& matrix);

struct VisionInstanceTransform {
    std::uintptr_t transform{};
    std::uint32_t instance_index{};
    ocarina::float4x4 local;
    std::uintptr_t optics{};
};

bool apply_vision_instance_transforms(::vision::Scene& scene, const std::vector<VisionInstanceTransform>& bindings,
                                      bool& visibility_changed);

struct VisionSkinnedMesh {
    std::uintptr_t geometry{};
    std::uint64_t model{};
    std::size_t mesh_index{};
    std::shared_ptr<::vision::Mesh> mesh;
};

// Retain the same material inputs used at import, including meshes without
// a native raster buffer. The immutable overrides identify the published edit.
struct VisionMaterialBinding {
    struct Surface {
        std::uint32_t instance;
        std::array<float, 4> color;
        std::shared_ptr<const MeshMaterialDevice> material;
        std::uint32_t material_index;
    };
    std::shared_ptr<const Materials::Overrides> overrides;
    std::shared_ptr<const Materials::Principled> principled;
    std::vector<Surface> surfaces;
};
using VisionMaterialBindings = std::unordered_map<std::uintptr_t, VisionMaterialBinding>;

bool try_update_vision_materials(::vision::Scene& scene, VisionMaterialBindings& bindings);

// Structured outcome of a geometry build pass. Lets callers distinguish a
// genuinely empty scene (no candidate objects at all) from a transient
// "data-not-ready" state (candidates existed but their CPU/GPU mesh data could
// not be loaded yet), so dynamic-scene rebuilds can retry only when warranted.
struct VisionBuildResult {
    VisionMaterialBindings material_bindings;
    std::vector<VisionSkinnedMesh> skinned_meshes;
    std::vector<VisionInstanceTransform> transforms;
    int instance_count = 0;   ///< ShapeInstances successfully added.
    int candidate_count = 0;  ///< Explicitly enabled objects with geometry (not raster visibility).
    int skipped_no_data = 0;  ///< Candidates skipped because mesh data was unavailable.
    int invalid_data = 0;     ///< Failed imports or malformed meshes; not a readiness delay.
    bool materials_only = false; ///< Existing mesh bindings and acceleration structures remain valid.

    [[nodiscard]] bool complete() const noexcept {
        return skipped_no_data == 0 && invalid_data == 0;
    }
};



// Stages all CPU data, then replaces the Vision scene's existing shapes from the
// CoronaEngine SharedDataHub (all enabled SceneDevice → actors → geometry).
//
// For each GeometryDevice that has a valid model_resource_handle:
//   - Reads CPU mesh vertices/indices from the Corona resource layer.
//   - Creates a Vision Mesh.
//   - Creates a Vision ShapeInstance with the object-to-world transform and
//     a PrincipledBSDF material mapped from the corresponding OpticsDevice.
//   - Adds it to the Vision scene via a ShapeGroup.
//
// After scene.prepare(), refresh instance bindings and lighting for a
// materials_only result. Otherwise use Pipeline::prepare_geometry().
//
// Returns a VisionBuildResult describing how many instances were added and
// whether any candidate objects were skipped due to missing mesh data.
// An incomplete result leaves existing Vision geometry unchanged. Callers must
// not advance their accepted scene revision until complete() is true.
VisionBuildResult build_vision_geometry(::vision::Scene& scene, const nlohmann::json* media = nullptr,
                                        const VisionMaterialBindings* published = nullptr);

// Readiness/diagnostics pass using the same CPU staging path as the build. Does
// not create a device or mutate a Vision scene. instance_count is the number of
// staged instances (including ready objects when other objects are pending).
VisionBuildResult inspect_vision_geometry();



}  // namespace Corona::Systems::Vision
