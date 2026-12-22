#pragma once

#include <CoronaEngine.h>
#include <CoronaEngineC.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Corona::Sdk::CApi {

void clear_error() noexcept;
const char* last_error_text() noexcept;
abi_status fail(abi_status status, const char* message) noexcept;
abi_status fail_status(Corona::Sdk::Status status, const char* context) noexcept;
abi_status check_header(const struct_header* header, std::size_t minimum_size) noexcept;
abi_status copy_text(const std::string& text, char* buffer, std::size_t* inout_size) noexcept;

bool valid_material_override(const material_override& value) noexcept;
Corona::Sdk::MaterialOverride to_cpp_material_override(const material_override& value);
bool valid_principled_desc(const principled_desc& value) noexcept;
Corona::Sdk::PrincipledDesc to_cpp_principled_desc(const principled_desc& value);
material_state to_abi_material_state(const Corona::Sdk::MaterialState& value) noexcept;
void to_abi_material_override(const Corona::Sdk::MaterialOverride& value,
                             material_override* out) noexcept;

template <class Fn>
abi_status guarded(Fn&& fn) noexcept {
    try {
        clear_error();
        return fn();
    } catch (const std::invalid_argument& error) {
        return fail(ABI_INVALID_ARGUMENT, error.what());
    } catch (const std::exception& error) {
        return fail(ABI_INTERNAL, error.what());
    } catch (...) {
        return fail(ABI_INTERNAL, "unknown exception");
    }
}

// Maps engine scenes to opaque C ABI handles. The engine's scene list is the
// authority; this table never owns or enumerates the scene set.
class SceneRegistry {
   public:
    std::uint64_t get_or_add(Corona::Sdk::Scene scene);
    bool find(std::uint64_t handle, Corona::Sdk::Scene& out) const;
    bool remove(std::uint64_t handle, Corona::Sdk::Scene& out);
    void clear();

   private:
    struct Entry {
        Corona::Sdk::Scene scene;
        std::uint64_t identity = 0;
    };

    mutable std::mutex mutex_;
    std::map<std::uint64_t, Entry> scenes_;
    std::map<std::uint64_t, std::uint64_t> scene_index_;
    std::uint64_t next_handle_ = 1;
};

struct ObjectRef {
    std::uint64_t scene = 0;
    std::uint64_t sdk = 0;
};

class ObjectRegistry {
   public:
    std::uint64_t add_actor(std::uint64_t scene, std::uint64_t sdk);
    std::uint64_t get_or_add_actor(std::uint64_t scene, std::uint64_t sdk);
    bool find_actor(std::uint64_t handle, std::uint64_t scene, std::uint64_t& out_sdk) const;
    void remove_actor(std::uint64_t handle);

    std::uint64_t add_camera(std::uint64_t scene, std::uint64_t sdk);
    std::uint64_t get_or_add_camera(std::uint64_t scene, std::uint64_t sdk);
    bool find_camera(std::uint64_t handle, std::uint64_t scene, std::uint64_t& out_sdk) const;
    void remove_camera(std::uint64_t handle);

    std::uint64_t add_model(std::uint64_t scene, std::uint64_t sdk);
    bool find_model(std::uint64_t handle, std::uint64_t scene, std::uint64_t& out_sdk) const;
    void remove_model(std::uint64_t handle);

    std::uint64_t add_sound(std::uint64_t scene, std::uint64_t sdk);
    bool find_sound(std::uint64_t handle, std::uint64_t scene, std::uint64_t& out_sdk) const;
    void remove_sound(std::uint64_t handle);

    std::uint64_t add_screenshot(std::uint64_t scene, std::uint64_t sdk);
    bool find_screenshot(std::uint64_t handle, std::uint64_t scene,
                         std::uint64_t& out_sdk) const;
    void remove_screenshot(std::uint64_t handle);

    std::uint64_t add_trigger(std::uint64_t scene, std::uint64_t sdk);
    bool find_trigger(std::uint64_t handle, std::uint64_t scene,
                      std::uint64_t& out_sdk) const;
    void remove_trigger(std::uint64_t handle);

    void remove_scene(std::uint64_t scene);
    void clear();

   private:
    mutable std::mutex mutex_;
    std::uint64_t next_handle_ = 1;
    std::map<std::uint64_t, ObjectRef> actors_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> actor_index_;
    std::map<std::uint64_t, ObjectRef> cameras_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> camera_index_;
    std::map<std::uint64_t, ObjectRef> models_;
    std::map<std::uint64_t, ObjectRef> sounds_;
    std::map<std::uint64_t, ObjectRef> screenshots_;
    std::map<std::uint64_t, ObjectRef> triggers_;
};

class TriggerEventsRegistry {
   public:
    std::uint64_t add(std::vector<Corona::Sdk::TriggerEvent> events);
    bool find(std::uint64_t handle, std::vector<Corona::Sdk::TriggerEvent>& out) const;
    bool remove(std::uint64_t handle);
    void clear();

   private:
    mutable std::mutex mutex_;
    std::map<std::uint64_t, std::vector<Corona::Sdk::TriggerEvent>> events_;
    std::uint64_t next_handle_ = 1;
};

SceneRegistry& scene_registry();
ObjectRegistry& object_registry();
TriggerEventsRegistry& trigger_events_registry();
abi_status lookup_scene(scene_handle handle, Corona::Sdk::Scene& out);

}  // namespace Corona::Sdk::CApi
