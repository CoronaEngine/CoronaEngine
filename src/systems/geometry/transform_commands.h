#pragma once

#include <core/shared_data_hub.h>

namespace Corona {

/// The owner and SDK preview must agree on matrix layout and partial TRS edits.
template <typename Pose>
inline void apply_transform_fields(Pose& pose, const TransformUpdateCommand& command) {
    if (has_transform_field(command.fields, TransformField::Position)) pose.position = command.position;
    if (has_transform_field(command.fields, TransformField::Rotation)) {
        pose.euler_rotation = command.euler_rotation;
    }
    if (has_transform_field(command.fields, TransformField::Scale)) pose.scale = command.scale;
    if (has_transform_field(command.fields, TransformField::Matrix)) {
        // Column-major authored basis, with translation stored only in position.
        for (int column = 0; column < 3; ++column) {
            for (int row = 0; row < 4; ++row) {
                pose.affine_basis[column][row] = command.matrix[column * 4 + row];
            }
        }
        pose.affine_basis[3] = ktm::fvec4{0.0f, 0.0f, 0.0f, 1.0f};
        pose.position = command.position;
        pose.euler_rotation = ktm::fvec3{0.0f, 0.0f, 0.0f};
        pose.scale = ktm::fvec3{1.0f, 1.0f, 1.0f};
    }
}

/// Owner thread only, after structural/network work and before Mechanics.
/// Return the component just written so the hub can project the exact result.
inline const ModelTransform* apply_transform_update(const TransformUpdateCommand& command) {
    auto* pose = find_transform(command.transform_handle);
    if (pose) apply_transform_fields(*pose, command);
    return pose;
}

}  // namespace Corona
