#pragma once

#include <CoronaEngine.h>
#include <CoronaEngineC.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <string>

namespace Corona::Sdk::CApi {

void clear_error();
const char* last_error_text();
ce_status fail(ce_status status, const std::string& message);
ce_status fail_status(Corona::Sdk::Status status, const char* context);
ce_status check_header(const ce_header* header, std::size_t minimum_size);
ce_status copy_text(const std::string& text, char* buffer, std::size_t* inout_size);

template <class Fn>
ce_status guarded(Fn&& fn) {
    clear_error();
    try {
        return fn();
    } catch (const std::exception& error) {
        return fail(CE_INTERNAL, error.what());
    } catch (...) {
        return fail(CE_INTERNAL, "unknown exception");
    }
}

class SceneRegistry {
   public:
    std::uint64_t add(Corona::Sdk::Scene scene);
    bool find(std::uint64_t handle, Corona::Sdk::Scene& out) const;
    bool remove(std::uint64_t handle, Corona::Sdk::Scene& out);
    void clear();
    std::size_t count() const;
    bool at(std::size_t index, std::uint64_t& out_handle) const;

   private:
    mutable std::mutex mutex_;
    std::map<std::uint64_t, Corona::Sdk::Scene> scenes_;
    std::uint64_t next_handle_ = 1;
};

SceneRegistry& scene_registry();
ce_status lookup_scene(ce_scene handle, Corona::Sdk::Scene& out);

}  // namespace Corona::Sdk::CApi
