#include "internal.h"

#include <cstdio>
#include <cstring>

namespace {

constexpr std::size_t kErrorBufferSize = 512;
thread_local char g_last_error[kErrorBufferSize] = {};

}  // namespace

namespace Corona::Sdk::CApi {

void clear_error() noexcept {
    g_last_error[0] = '\0';
}

const char* last_error_text() noexcept {
    return g_last_error;
}

abi_status fail(abi_status status, const char* message) noexcept {
    const char* text = message == nullptr ? "" : message;
    std::snprintf(g_last_error, sizeof(g_last_error), "%s", text);
    return status;
}

abi_status fail_status(Corona::Sdk::Status status, const char* context) noexcept {
    if (status == Corona::Sdk::Status::Ok) return ABI_OK;
    const char* prefix = context == nullptr ? "" : context;
    std::snprintf(g_last_error, sizeof(g_last_error), "%s%s%s", prefix,
                  prefix[0] == '\0' ? "" : ": ", Corona::Sdk::to_string(status));
    return static_cast<abi_status>(status);
}

abi_status check_header(const struct_header* header, std::size_t minimum_size) noexcept {
    if (header == nullptr) return fail(ABI_INVALID_ARGUMENT, "descriptor is required");
    if (header->size < minimum_size) {
        return fail(ABI_INVALID_ARGUMENT, "descriptor is too small");
    }
    if (header->version == 0) {
        return fail(ABI_INVALID_ARGUMENT, "descriptor version is invalid");
    }
    if (header->version > STRUCT_VERSION) {
        return fail(ABI_UNSUPPORTED, "descriptor version is not supported");
    }
    return ABI_OK;
}

}  // namespace Corona::Sdk::CApi
