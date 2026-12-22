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

abi_status copy_text(const std::string& text, char* buffer, std::size_t* inout_size) noexcept {
    if (inout_size == nullptr) {
        return fail(ABI_INVALID_ARGUMENT, "size output is required");
    }
    const std::size_t needed = text.size() + 1;
    if (buffer == nullptr || *inout_size < needed) {
        *inout_size = needed;
        return fail(ABI_BUFFER_TOO_SMALL, "output buffer is too small");
    }
    std::memcpy(buffer, text.c_str(), needed);
    *inout_size = needed;
    return ABI_OK;
}

std::uint64_t SceneRegistry::get_or_add(Corona::Sdk::Scene scene) {
    const std::uint64_t identity = scene.internal_id();
    if (identity == 0) return 0;

    std::lock_guard<std::mutex> lock(mutex_);
    const auto existing = scene_index_.find(identity);
    if (existing != scene_index_.end()) {
        const auto entry = scenes_.find(existing->second);
        if (entry != scenes_.end() && entry->second.scene.internal_id() != 0) {
            return entry->first;
        }
        if (entry != scenes_.end()) scenes_.erase(entry);
        scene_index_.erase(existing);
    }

    const std::uint64_t handle = next_handle_++;
    scenes_.emplace(handle, Entry{std::move(scene), identity});
    scene_index_.emplace(identity, handle);
    return handle;
}

bool SceneRegistry::find(std::uint64_t handle, Corona::Sdk::Scene& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = scenes_.find(handle);
    if (found == scenes_.end()) return false;
    out = found->second.scene;
    return true;
}

bool SceneRegistry::remove(std::uint64_t handle, Corona::Sdk::Scene& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = scenes_.find(handle);
    if (found == scenes_.end()) return false;
    out = found->second.scene;
    scene_index_.erase(found->second.identity);
    scenes_.erase(found);
    return true;
}

void SceneRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    scenes_.clear();
    scene_index_.clear();
}

std::uint64_t ObjectRegistry::add_actor(std::uint64_t scene, std::uint64_t sdk) {
    return get_or_add_actor(scene, sdk);
}

std::uint64_t ObjectRegistry::get_or_add_actor(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = std::make_pair(scene, sdk);
    const auto found = actor_index_.find(key);
    if (found != actor_index_.end()) return found->second;
    const std::uint64_t handle = next_handle_++;
    actors_.emplace(handle, ObjectRef{scene, sdk});
    actor_index_.emplace(key, handle);
    return handle;
}

bool ObjectRegistry::find_actor(std::uint64_t handle, std::uint64_t scene,
                                std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = actors_.find(handle);
    if (found == actors_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_actor(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = actors_.find(handle);
    if (found == actors_.end()) return;
    actor_index_.erase(std::make_pair(found->second.scene, found->second.sdk));
    actors_.erase(found);
}

std::uint64_t ObjectRegistry::add_camera(std::uint64_t scene, std::uint64_t sdk) {
    return get_or_add_camera(scene, sdk);
}

std::uint64_t ObjectRegistry::get_or_add_camera(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = std::make_pair(scene, sdk);
    const auto found = camera_index_.find(key);
    if (found != camera_index_.end()) return found->second;
    const std::uint64_t handle = next_handle_++;
    cameras_.emplace(handle, ObjectRef{scene, sdk});
    camera_index_.emplace(key, handle);
    return handle;
}

bool ObjectRegistry::find_camera(std::uint64_t handle, std::uint64_t scene,
                                 std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = cameras_.find(handle);
    if (found == cameras_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_camera(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = cameras_.find(handle);
    if (found == cameras_.end()) return;
    camera_index_.erase(std::make_pair(found->second.scene, found->second.sdk));
    cameras_.erase(found);
}

std::uint64_t ObjectRegistry::add_model(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    models_.emplace(handle, ObjectRef{scene, sdk});
    return handle;
}

bool ObjectRegistry::find_model(std::uint64_t handle, std::uint64_t scene,
                                std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = models_.find(handle);
    if (found == models_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_model(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    models_.erase(handle);
}

std::uint64_t ObjectRegistry::add_sound(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    sounds_.emplace(handle, ObjectRef{scene, sdk});
    return handle;
}

bool ObjectRegistry::find_sound(std::uint64_t handle, std::uint64_t scene,
                                std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = sounds_.find(handle);
    if (found == sounds_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_sound(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    sounds_.erase(handle);
}

std::uint64_t ObjectRegistry::add_screenshot(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    screenshots_.emplace(handle, ObjectRef{scene, sdk});
    return handle;
}

bool ObjectRegistry::find_screenshot(std::uint64_t handle, std::uint64_t scene,
                                     std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = screenshots_.find(handle);
    if (found == screenshots_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_screenshot(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    screenshots_.erase(handle);
}

std::uint64_t ObjectRegistry::add_trigger(std::uint64_t scene, std::uint64_t sdk) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    triggers_.emplace(handle, ObjectRef{scene, sdk});
    return handle;
}

bool ObjectRegistry::find_trigger(std::uint64_t handle, std::uint64_t scene,
                                  std::uint64_t& out_sdk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = triggers_.find(handle);
    if (found == triggers_.end() || found->second.scene != scene) return false;
    out_sdk = found->second.sdk;
    return true;
}

void ObjectRegistry::remove_trigger(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    triggers_.erase(handle);
}

void ObjectRegistry::remove_scene(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = actors_.begin(); it != actors_.end();) {
        if (it->second.scene == scene) {
            actor_index_.erase(std::make_pair(it->second.scene, it->second.sdk));
            it = actors_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = cameras_.begin(); it != cameras_.end();) {
        if (it->second.scene == scene) {
            camera_index_.erase(std::make_pair(it->second.scene, it->second.sdk));
            it = cameras_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = models_.begin(); it != models_.end();) {
        if (it->second.scene == scene) {
            it = models_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = sounds_.begin(); it != sounds_.end();) {
        if (it->second.scene == scene) {
            it = sounds_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = screenshots_.begin(); it != screenshots_.end();) {
        if (it->second.scene == scene) {
            it = screenshots_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = triggers_.begin(); it != triggers_.end();) {
        if (it->second.scene == scene) {
            it = triggers_.erase(it);
        } else {
            ++it;
        }
    }
}

void ObjectRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    actors_.clear();
    actor_index_.clear();
    cameras_.clear();
    camera_index_.clear();
    models_.clear();
    sounds_.clear();
    screenshots_.clear();
    triggers_.clear();
}

SceneRegistry& scene_registry() {
    static SceneRegistry registry;
    return registry;
}

ObjectRegistry& object_registry() {
    static ObjectRegistry registry;
    return registry;
}

std::uint64_t TriggerEventsRegistry::add(std::vector<Corona::Sdk::TriggerEvent> events) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t handle = next_handle_++;
    events_.emplace(handle, std::move(events));
    return handle;
}

bool TriggerEventsRegistry::find(
    std::uint64_t handle, std::vector<Corona::Sdk::TriggerEvent>& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = events_.find(handle);
    if (found == events_.end()) return false;
    out = found->second;
    return true;
}

bool TriggerEventsRegistry::remove(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_.erase(handle) != 0;
}

void TriggerEventsRegistry::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.clear();
}

TriggerEventsRegistry& trigger_events_registry() {
    static TriggerEventsRegistry registry;
    return registry;
}

abi_status lookup_scene(scene_handle handle, Corona::Sdk::Scene& out) {
    if (handle.bits == 0) {
        return fail(ABI_INVALID_ARGUMENT, "scene handle is invalid");
    }
    Corona::Sdk::Scene candidate;
    if (!scene_registry().find(handle.bits, candidate)) {
        object_registry().remove_scene(handle.bits);
        return fail(ABI_NOT_FOUND, "scene handle was not found");
    }
    if (candidate.internal_id() == 0) {
        Corona::Sdk::Scene removed;
        (void)scene_registry().remove(handle.bits, removed);
        object_registry().remove_scene(handle.bits);
        return fail(ABI_NOT_FOUND, "scene handle is stale");
    }
    out = candidate;
    return ABI_OK;
}

static_assert(sizeof(struct_header) == 8, "struct_header must contain two uint32_t fields");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Ok) == ABI_OK,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::InvalidArgument) ==
                  ABI_INVALID_ARGUMENT,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::WrongThread) == ABI_WRONG_THREAD,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::StaleHandle) == ABI_STALE_HANDLE,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::NotFound) == ABI_NOT_FOUND,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Unsupported) == ABI_UNSUPPORTED,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::IoError) == ABI_IO_ERROR,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::OutOfMemory) == ABI_OUT_OF_MEMORY,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::ShuttingDown) == ABI_SHUTTING_DOWN,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::Internal) == ABI_INTERNAL,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::Status::NotReady) == ABI_NOT_READY,
              "status mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::AssetState::Queued) ==
                  ASSET_QUEUED,
              "asset state mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::AssetState::Loading) ==
                  ASSET_LOADING,
              "asset state mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::AssetState::Ready) == ASSET_READY,
              "asset state mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::AssetState::Failed) ==
                  ASSET_FAILED,
              "asset state mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::BodyType::Static) == BODY_STATIC,
              "body type mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::BodyType::Dynamic) == BODY_DYNAMIC,
              "body type mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::BodyType::Phantom) == BODY_PHANTOM,
              "body type mapping changed");
static_assert(static_cast<std::uint32_t>(Corona::Sdk::BodyType::Kinematic) ==
                  BODY_KINEMATIC,
              "body type mapping changed");

}  // namespace Corona::Sdk::CApi
