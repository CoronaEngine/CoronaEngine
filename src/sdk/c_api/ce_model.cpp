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
        geometry.model_id = desc->model_id;
        geometry.import_flags = desc->import_flags;
        geometry.scale = desc->scale;

        Result<ModelId> imported = scene.import_model(path, geometry);
        if (!imported) return CApi::fail_status(imported.status(), "import_model");
        out_model->bits = imported.value().bits;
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
        *out_state = static_cast<ce_asset_state>(scene.model_state(ModelId{model_handle.bits}));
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
        return CApi::fail_status(scene.release_model(ModelId{model_handle.bits}),
                                 "release_model");
    });
}
