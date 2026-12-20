#include "ce_internal.h"

using namespace Corona::Sdk;

ce_status ce_model_import(ce_scene scene_handle, const char* path,
                          const ce_geometry_desc* desc, ce_model* out_model) {
    return CApi::guarded([&]() -> ce_status {
        if (path == nullptr || path[0] == '\0') {
            return CApi::fail(CE_INVALID_ARGUMENT, "model path is required");
        }
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "geometry descriptor is required");
        }
        if (out_model == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "model output is required");
        }
        *out_model = ce_model{0};
        const ce_status header_status =
            CApi::check_header(&desc->header, sizeof(ce_geometry_desc));
        if (header_status != CE_OK) return header_status;
        if (desc->model == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "geometry model path is required");
        }

        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;

        GeometryDesc geometry{};
        corona_geometry_desc_default(&geometry);
        geometry.model = desc->model;
        geometry.import_flags = desc->import_flags;
        geometry.scale = desc->scale;

        Result<ModelId> imported = scene.import_model(path, geometry);
        if (!imported) return CApi::fail_status(imported.status(), "import_model");
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().add_model(scene_handle.bits, imported.value().bits);
        } catch (...) {
            (void)scene.release_model(imported.value());
            return CApi::fail(CE_INTERNAL, "model registry allocation failed");
        }
        out_model->bits = handle;
        return CE_OK;
    });
}

ce_status ce_model_state(ce_scene scene_handle, ce_model model_handle,
                         ce_asset_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "model state output is required");
        }
        if (model_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "model handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_model = 0;
        if (!CApi::object_registry().find_model(model_handle.bits, scene_handle.bits, sdk_model)) {
            return CApi::fail(CE_NOT_FOUND, "model handle was not found in this scene");
        }
        *out_state = static_cast<ce_asset_state>(scene.model_state(ModelId{sdk_model}));
        return CE_OK;
    });
}

ce_status ce_model_release(ce_scene scene_handle, ce_model model_handle) {
    return CApi::guarded([&]() -> ce_status {
        if (model_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "model handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_model = 0;
        if (!CApi::object_registry().find_model(model_handle.bits, scene_handle.bits, sdk_model)) {
            return CApi::fail(CE_NOT_FOUND, "model handle was not found in this scene");
        }
        const Status released = scene.release_model(ModelId{sdk_model});
        if (released == Status::Ok || released == Status::StaleHandle ||
            released == Status::NotFound) {
            CApi::object_registry().remove_model(model_handle.bits);
        }
        return CApi::fail_status(released, "release_model");
    });
}
