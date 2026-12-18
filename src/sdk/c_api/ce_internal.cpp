#include "ce_internal.h"

#include <cstring>
#include <iterator>
#include <utility>

namespace {

thread_local std::string g_last_error;

}  // namespace

namespace Corona::Sdk::CApi {

void clear_error() {
    g_last_error.clear();
}

const char* last_error_text() {
    return g_last_error.c_str();
}

ce_status fail(ce_status status, const std::string& message) {
    g_last_error = message;
    return status;
}

ce_status fail_status(Corona::Sdk::Status status, const char* context) {
    if (status == Corona::Sdk::Status::Ok) return CE_OK;
    return fail(static_cast<ce_status>(status),
                std::string(context) + ": " + Corona::Sdk::to_string(status));
}

ce_status check_header(const ce_header* header, std::size_t minimum_size) {
    if (header == nullptr) return fail(CE_INVALID_ARGUMENT, "descriptor is required");
    if (header->size < minimum_size) {
        return fail(CE_INVALID_ARGUMENT, "descriptor is too small");
    }
    if (header->version == 0) {
        return fail(CE_INVALID_ARGUMENT, "descriptor version is invalid");
    }
    if (header->version > CE_STRUCT_VERSION) {
        return fail(CE_UNSUPPORTED, "descriptor version is not supported");
    }
    return CE_OK;
}

ce_status copy_text(const std::string& text, char* buffer, std::size_t* inout_size) {
    if (inout_size == nullptr) {
        return fail(CE_INVALID_ARGUMENT, "size output is required");
    }
    const std::size_t needed = text.size() + 1;
    if (buffer == nullptr || *inout_size < needed) {
        *inout_size = needed;
        return fail(CE_BUFFER_TOO_SMALL, "output buffer is too small");
    }
    std::memcpy(buffer, text.c_str(), needed);
    *inout_size = needed;
    return CE_OK;
}

std::uint64_t SceneRegistry::add(Corona::Sdk::Scene scene) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    scenes_.emplace(handle, std::move(scene));
    return handle;
}

bool SceneRegistry::find(std::uint64_t handle, Corona::Sdk::Scene& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = scenes_.find(handle);
    if (found == scenes_.end()) return false;
    out = found->second;
    return true;
}

bool SceneRegistry::remove(std::uint64_t handle, Corona::Sdk::Scene& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = scenes_.find(handle);
    if (found == scenes_.end()) return false;
    out = found->second;
    scenes_.erase(found);
    return true;
}

void SceneRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    scenes_.clear();
}

std::size_t SceneRegistry::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return scenes_.size();
}

bool SceneRegistry::at(std::size_t index, std::uint64_t& out_handle) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= scenes_.size()) return false;
    auto it = scenes_.begin();
    std::advance(it, static_cast<std::ptrdiff_t>(index));
    out_handle = it->first;
    return true;
}

SceneRegistry& scene_registry() {
    static SceneRegistry registry;
    return registry;
}

ce_status lookup_scene(ce_scene handle, Corona::Sdk::Scene& out) {
    if (handle.bits == 0) {
        return fail(CE_INVALID_ARGUMENT, "scene handle is invalid");
    }
    if (!scene_registry().find(handle.bits, out)) {
        return fail(CE_NOT_FOUND, "scene handle was not found");
    }
    return CE_OK;
}

static_assert(sizeof(ce_header) == 8, "ce_header must contain two uint32_t fields");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Ok) == CE_OK,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::InvalidArgument) ==
                  CE_INVALID_ARGUMENT,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::WrongThread) == CE_WRONG_THREAD,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::StaleHandle) == CE_STALE_HANDLE,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::NotFound) == CE_NOT_FOUND,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Unsupported) == CE_UNSUPPORTED,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::IoError) == CE_IO_ERROR,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::OutOfMemory) == CE_OUT_OF_MEMORY,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::ShuttingDown) == CE_SHUTTING_DOWN,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Internal) == CE_INTERNAL,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::NotReady) == CE_NOT_READY,
              "status mapping changed");

}  // namespace Corona::Sdk::CApi
