#include "ce_internal.h"

#include <filesystem>
#include <resource/resource_manager.h>

using namespace Corona::Sdk;

ce_status ce_texture_import(const char* path, uint64_t* out_resource_id) {
    return CApi::guarded([&]() -> ce_status {
        if (path == nullptr || path[0] == '\0') {
            return CApi::fail(CE_INVALID_ARGUMENT, "texture path is required");
        }
        if (out_resource_id == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "texture resource output is required");
        }
        *out_resource_id = 0;
        try {
            const auto id = Corona::Resource::ResourceManager::get_instance().import_sync(
                std::filesystem::u8path(path));
            *out_resource_id = static_cast<uint64_t>(id);
            return CE_OK;
        } catch (const std::exception& error) {
            return CApi::fail(CE_INTERNAL, error.what());
        } catch (...) {
            return CApi::fail(CE_INTERNAL, "texture import failed");
        }
    });
}
