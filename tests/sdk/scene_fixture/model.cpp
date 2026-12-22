#include "internal.h"

using namespace Corona::Sdk;

abi_status model_import(scene_handle scene_id, const char* path,
                          const geometry_desc* desc, model_handle* out_model) {
    return CApi::guarded([&]() -> abi_status {
        if (path == nullptr || path[0] == '\0') {
            return CApi::fail(ABI_INVALID_ARGUMENT, "model path is required");
        }
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "geometry descriptor is required");
        }
        if (out_model == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "model output is required");
        }
        *out_model = model_handle{0};
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(geometry_desc));
        if (header_status != ABI_OK) return header_status;
        if (desc->model == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "geometry model path is required");
        }

        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;

        GeometryDesc geometry{};
        corona_geometry_desc_default(&geometry);
        geometry.model = desc->model;
        geometry.import_flags = desc->import_flags;
        geometry.scale = desc->scale;

        Result<ModelId> imported = scene.import_model(path, geometry);
        if (!imported) return CApi::fail_status(imported.status(), "import_model");
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_model(scene_id.bits, imported.value().bits);
        } catch (...) {
            (void)scene.release_model(imported.value());
            return CApi::fail(ABI_INTERNAL, "model registry allocation failed");
        }
        out_model->bits = handle;
        return ABI_OK;
    });
}

abi_status model_state(scene_handle scene_id, model_handle model_id,
                         asset_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "model state output is required");
        }
        if (model_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "model handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_model = 0;
        if (!CApi::object_registry().find_model(model_id.bits, scene_id.bits, sdk_model)) {
            return CApi::fail(ABI_NOT_FOUND, "model handle was not found in this scene");
        }
        *out_state = static_cast<asset_state>(scene.model_state(ModelId{sdk_model}));
        return ABI_OK;
    });
}

abi_status model_release(scene_handle scene_id, model_handle model_id) {
    return CApi::guarded([&]() -> abi_status {
        if (model_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "model handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_model = 0;
        if (!CApi::object_registry().find_model(model_id.bits, scene_id.bits, sdk_model)) {
            return CApi::fail(ABI_NOT_FOUND, "model handle was not found in this scene");
        }
        const Status released = scene.release_model(ModelId{sdk_model});
        if (released == Status::Ok || released == Status::StaleHandle ||
            released == Status::NotFound) {
            CApi::object_registry().remove_model(model_id.bits);
        }
        return CApi::fail_status(released, "release_model");
    });
}
