# Opt-in only, in a separate diagnostic build of the reference checkout.
# The original P0 plugin can snapshot textures but omits the NRD settings.
# Compile a build-tree copy of that translation unit into the plugin. The
# unmodified static archive still supplies every other kernel and the replay.
include("${CMAKE_CURRENT_LIST_DIR}/attach.cmake")

function(corona_record_reblur_settings)
    set(directory "${PROJECT_SOURCE_DIR}/src/vision/render_core/denoiser/ReBLUR")
    set(implementation "${directory}/edsl_nrd.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${implementation}")
    file(READ "${implementation}" source)
    set(anchor "check_edsl(nrd::SetCommonSettings(*r.instance, common)")
    string(FIND "${source}" "${anchor}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "The ReBLUR recorder requires the P0 SetCommonSettings call site")
    endif()
    set(record [=[
        if (!snapshot_directory.empty()) {
            const auto prefix = snapshot_prefix(p.frame, layer, 0u);
            if (std::filesystem::exists(snapshot_directory / (prefix + ".common.bin"))) {
                // The scene probe restarts at frame zero after the camera move.
                // Keep the first continuous sequence and all its original bytes.
                snapshot_directory.clear();
            } else {
                if (p.frame == 0u && layer == 0u) {
                    std::ofstream layout(snapshot_directory / "settings_layout.json");
                    layout << reblur_packed_replay::settings_layout().dump(2);
                    require_edsl(bool(layout), "settings layout write failed");
                }
                auto save = [&](const auto &value, size_t used, const char *suffix) {
                    // Both NRD 4.14.3 records end in a bool. Zero the trailing
                    // ABI padding so the capture hash is stable across processes.
                    std::array<char, sizeof(value)> bytes{};
                    std::memcpy(bytes.data(), &value, used);
                    std::ofstream file(snapshot_directory / (prefix + suffix), std::ios::binary);
                    file.write(bytes.data(), bytes.size());
                    require_edsl(bool(file), "settings write failed");
                };
                save(common, offsetof(nrd::CommonSettings, enableValidation)
                                 + sizeof(common.enableValidation), ".common.bin");
                save(method, offsetof(nrd::ReblurSettings, usePrepassOnlyForSpecularMotionEstimation)
                                 + sizeof(method.usePrepassOnlyForSpecularMotionEstimation), ".method.bin");
            }
        }
    ]=])
    string(REPLACE "${anchor}" "${record}${anchor}" source "${source}")
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/record_reblur.cpp")
    file(CONFIGURE OUTPUT "${probe}" CONTENT "#include \"reblur_settings_layout.h\"\n${source}" @ONLY)
    target_sources(vision-denoiser-ReBLUR PRIVATE "${probe}")
    target_include_directories(vision-denoiser-ReBLUR PRIVATE "${directory}"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../integration")
endfunction()
cmake_language(DEFER CALL corona_record_reblur_settings)
