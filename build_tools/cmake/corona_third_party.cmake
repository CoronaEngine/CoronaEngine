# ==============================================================================
# corona_third_party.cmake
#
# Third-party libraries are Git submodules under third_party/. This file builds
# or exposes the targets the engine and Horizon link against; binary SDKs
# (CEF, Slang, FFmpeg) are fetched as pinned archives by the bootstrap step.
# ==============================================================================

include_guard(GLOBAL)

set(CORONA_THIRD_PARTY_DIR "${PROJECT_SOURCE_DIR}/third_party")
set(CORONA_DEPENDENCY_CACHE_DIR "${PROJECT_SOURCE_DIR}/.workspace/cache/dependencies")
set(CORONA_THIRD_PARTY_PACKAGE_DIR "${CORONA_BUILD_TOOLS_DIR}/cmake/third_party_packages")

function(corona_third_party_require relative_path)
    if(NOT EXISTS "${CORONA_THIRD_PARTY_DIR}/${relative_path}")
        message(FATAL_ERROR
            "[3rdparty] Missing dependency source '${relative_path}' under third_party/. "
            "Run 'git submodule update --init --recursive --depth 1' or "
            "'python build_tools/dev.py install'.")
    endif()
endfunction()

function(corona_require_target target_name package_name)
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "[3rdparty] Expected target '${target_name}' from '${package_name}'")
    endif()
endfunction()

function(corona_make_interface_target target_name)
    if(TARGET ${target_name})
        return()
    endif()
    add_library(${target_name} INTERFACE)
    target_link_libraries(${target_name} INTERFACE ${ARGN})
endfunction()

function(corona_strip_msvc_charset_interface target_name)
    if(NOT MSVC OR NOT TARGET ${target_name})
        return()
    endif()

    set(_corona_legacy_charset_regex "/(source|execution)-charset:utf-8")
    set(_corona_stripped FALSE)
    foreach(_corona_property COMPILE_OPTIONS INTERFACE_COMPILE_OPTIONS)
        get_target_property(_corona_options ${target_name} ${_corona_property})
        if(NOT _corona_options)
            continue()
        endif()
        set(_corona_options_kept "")
        foreach(_opt IN LISTS _corona_options)
            if(_opt MATCHES "${_corona_legacy_charset_regex}")
                set(_corona_stripped TRUE)
            else()
                list(APPEND _corona_options_kept "${_opt}")
            endif()
        endforeach()
        set_property(TARGET ${target_name} PROPERTY ${_corona_property} "${_corona_options_kept}")
    endforeach()
    if(_corona_stripped)
        message(STATUS "[3rdparty] Normalized MSVC charset flags on ${target_name}")
    endif()
endfunction()

function(corona_imported_interface target_name)
    if(NOT TARGET ${target_name})
        add_library(${target_name} INTERFACE IMPORTED GLOBAL)
    endif()
    if(ARGN)
        target_include_directories(${target_name} INTERFACE ${ARGN})
    endif()
endfunction()

find_package(Threads REQUIRED)

# ------------------------------------------------------------------------------
# Header-only dependencies
# ------------------------------------------------------------------------------
foreach(_dependency IN ITEMS ktm pfr nlohmann_json cxxopts entt
        vulkan-headers vulkan-memory-allocator tinyexr tracy)
    corona_third_party_require("${_dependency}/CMakeLists.txt")
endforeach()
corona_third_party_require("stb/stb_image.h")
corona_third_party_require("imgui/imgui.cpp")
corona_third_party_require("miniaudio/miniaudio.h")
corona_third_party_require("nlohmann_json/single_include/nlohmann/json.hpp")
corona_third_party_require("cxxopts/include/cxxopts.hpp")
corona_third_party_require("entt/src/entt/entt.hpp")
corona_third_party_require("vulkan-memory-allocator/include/vk_mem_alloc.h")
corona_third_party_require("tinybvh/tiny_bvh.h")
corona_third_party_require("tinyexr/tinyexr.h")
corona_third_party_require("tracy/public/TracyClient.cpp")

corona_imported_interface(ktm::ktm "${CORONA_THIRD_PARTY_DIR}/ktm")
target_compile_features(ktm::ktm INTERFACE cxx_std_17)

corona_imported_interface(pfr::pfr "${CORONA_THIRD_PARTY_DIR}/pfr/include")
corona_imported_interface(stb::stb "${CORONA_THIRD_PARTY_DIR}/stb")
corona_imported_interface(miniaudio::miniaudio "${CORONA_THIRD_PARTY_DIR}/miniaudio")
corona_imported_interface(nlohmann_json::nlohmann_json
    "${CORONA_THIRD_PARTY_DIR}/nlohmann_json/single_include")
corona_imported_interface(cxxopts::cxxopts "${CORONA_THIRD_PARTY_DIR}/cxxopts/include")
corona_imported_interface(EnTT::EnTT "${CORONA_THIRD_PARTY_DIR}/entt/src")
target_compile_features(EnTT::EnTT INTERFACE cxx_std_17)
# shared_data_hub.h (included by most engine targets) uses EnTT directly; keep
# its include root global as the Conan recipe's target did before.
get_target_property(CORONA_ENTT_INCLUDE_DIRS EnTT::EnTT INTERFACE_INCLUDE_DIRECTORIES)
include_directories(${CORONA_ENTT_INCLUDE_DIRS})
corona_imported_interface(tinybvh::tinybvh "${CORONA_THIRD_PARTY_DIR}/tinybvh")

# Compatibility names used by the engine CMake modules.
corona_make_interface_target(stb_headers stb::stb)
corona_make_interface_target(miniaudio_headers miniaudio::miniaudio)
corona_make_interface_target(nlohmann_json nlohmann_json::nlohmann_json)
corona_make_interface_target(cxxopts cxxopts::cxxopts)

# tinyexr is header-only. Horizon uses its default miniz backend, while the
# engine's image.cpp selects stb's zlib backend before including tinyexr.h.
add_library(corona_miniz STATIC "${CORONA_THIRD_PARTY_DIR}/tinyexr/deps/miniz/miniz.c")
target_include_directories(corona_miniz PUBLIC "${CORONA_THIRD_PARTY_DIR}/tinyexr/deps/miniz")
add_library(tinyexr::tinyexr INTERFACE IMPORTED GLOBAL)
target_include_directories(tinyexr::tinyexr INTERFACE
    "${CORONA_THIRD_PARTY_DIR}/tinyexr"
    "${CORONA_THIRD_PARTY_DIR}/tinyexr/deps/miniz")
target_link_libraries(tinyexr::tinyexr INTERFACE corona_miniz)
corona_make_interface_target(tinyexr_headers tinyexr::tinyexr)

# ------------------------------------------------------------------------------
# Vulkan headers, loader, Volk, and VMA
# ------------------------------------------------------------------------------
set(VULKAN_HEADERS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(VULKAN_HEADERS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(VULKAN_HEADERS_ENABLE_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/vulkan-headers"
    "${CMAKE_BINARY_DIR}/third_party/vulkan-headers" EXCLUDE_FROM_ALL)
if(NOT TARGET vulkan-headers::vulkan-headers)
    add_library(vulkan-headers::vulkan-headers ALIAS Vulkan-Headers)
endif()

corona_imported_interface(GPUOpen::VulkanMemoryAllocator
    "${CORONA_THIRD_PARTY_DIR}/vulkan-memory-allocator/include")
target_link_libraries(GPUOpen::VulkanMemoryAllocator INTERFACE Vulkan::Headers)
add_library(vulkan-memory-allocator::vulkan-memory-allocator INTERFACE IMPORTED GLOBAL)
target_link_libraries(vulkan-memory-allocator::vulkan-memory-allocator INTERFACE
    GPUOpen::VulkanMemoryAllocator Vulkan::Headers)

set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
set(VOLK_HEADERS_ONLY OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/volk"
    "${CMAKE_BINARY_DIR}/third_party/volk" EXCLUDE_FROM_ALL)
target_link_libraries(volk PUBLIC Vulkan::Headers)

set(VulkanHeaders_DIR "${CORONA_THIRD_PARTY_PACKAGE_DIR}/VulkanHeaders" CACHE PATH "" FORCE)
set(BUILD_WERROR OFF CACHE BOOL "" FORCE)
set(BUILD_WSI_XCB_SUPPORT OFF CACHE BOOL "" FORCE)
set(BUILD_WSI_XLIB_SUPPORT OFF CACHE BOOL "" FORCE)
set(BUILD_WSI_XLIB_XRANDR_SUPPORT OFF CACHE BOOL "" FORCE)
set(BUILD_WSI_WAYLAND_SUPPORT OFF CACHE BOOL "" FORCE)
set(BUILD_WSI_DIRECTFB_SUPPORT OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/vulkan-loader"
    "${CMAKE_BINARY_DIR}/third_party/vulkan-loader" EXCLUDE_FROM_ALL)
# Linux/macOS loader dependencies: the loader uses dlopen for WSI; keep the
# defaults minimal on Linux without pulling X11/Wayland development packages.

# ------------------------------------------------------------------------------
# Small/medium CMake libraries
# ------------------------------------------------------------------------------
set(FMT_DOC OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
set(FMT_PEDANTIC OFF CACHE BOOL "" FORCE)
set(FMT_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/fmt"
    "${CMAKE_BINARY_DIR}/third_party/fmt" EXCLUDE_FROM_ALL)

set(XXHASH_BUILD_XXHSUM OFF CACHE BOOL "" FORCE)
set(XXHASH_BUNDLED_MODE ON CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/xxhash/cmake_unofficial"
    "${CMAKE_BINARY_DIR}/third_party/xxhash" EXCLUDE_FROM_ALL)

set(QUILL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QUILL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(QUILL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(QUILL_DOCS_GEN OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/quill"
    "${CMAKE_BINARY_DIR}/third_party/quill" EXCLUDE_FROM_ALL)

set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/spirv-cross"
    "${CMAKE_BINARY_DIR}/third_party/spirv-cross" EXCLUDE_FROM_ALL)

set(SPIRV-Headers_SOURCE_DIR "${CORONA_THIRD_PARTY_DIR}/spirv-headers")
set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
set(SPIRV_TOOLS_BUILD_STATIC ON CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/spirv-tools"
    "${CMAKE_BINARY_DIR}/third_party/spirv-tools" EXCLUDE_FROM_ALL)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/sdl"
    "${CMAKE_BINARY_DIR}/third_party/sdl" EXCLUDE_FROM_ALL)

# Embed the SDL ImGui objects in the host UI archive. A separate static
# library can resolve symbols from Vision's private ImGui first on MSVC.
add_library(corona-imgui OBJECT
    "${CORONA_THIRD_PARTY_DIR}/imgui/imgui.cpp"
    "${CORONA_THIRD_PARTY_DIR}/imgui/imgui_draw.cpp"
    "${CORONA_THIRD_PARTY_DIR}/imgui/imgui_tables.cpp"
    "${CORONA_THIRD_PARTY_DIR}/imgui/imgui_widgets.cpp"
    "${CORONA_THIRD_PARTY_DIR}/imgui/imgui_demo.cpp"
    "${CORONA_THIRD_PARTY_DIR}/imgui/backends/imgui_impl_sdl3.cpp")
add_library(corona::imgui ALIAS corona-imgui)
target_compile_features(corona-imgui PUBLIC cxx_std_17)
target_include_directories(corona-imgui PUBLIC "${CORONA_THIRD_PARTY_DIR}/imgui")
target_link_libraries(corona-imgui PUBLIC SDL3::SDL3-static)
if(WIN32)
    target_link_libraries(corona-imgui PUBLIC imm32 user32 shell32)
endif()

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/glfw"
    "${CMAKE_BINARY_DIR}/third_party/glfw" EXCLUDE_FROM_ALL)
if(NOT TARGET glfw3::glfw)
    add_library(glfw3::glfw ALIAS glfw)
endif()

set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
set(MESHOPT_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/meshoptimizer"
    "${CMAKE_BINARY_DIR}/third_party/meshoptimizer" EXCLUDE_FROM_ALL)
if(NOT TARGET meshoptimizer::meshoptimizer)
    add_library(meshoptimizer::meshoptimizer ALIAS meshoptimizer)
endif()

set(ASTCENC_CLI OFF CACHE BOOL "" FORCE)
set(ASTCENC_UNITTEST OFF CACHE BOOL "" FORCE)
set(ASTCENC_SHAREDLIB OFF CACHE BOOL "" FORCE)
set(ASTCENC_WERROR OFF CACHE BOOL "" FORCE)
if(APPLE)
    set(ASTCENC_UNIVERSAL_BUILD OFF CACHE BOOL "" FORCE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|ARM64")
        set(ASTCENC_ISA_NEON ON CACHE BOOL "" FORCE)
        set(_corona_astc_target astcenc-neon-static)
    else()
        set(ASTCENC_ISA_SSE41 ON CACHE BOOL "" FORCE)
        set(_corona_astc_target astcenc-sse41-static)
    endif()
else()
    set(_corona_astc_target astcenc-native-static)
endif()
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/astc-encoder"
    "${CMAKE_BINARY_DIR}/third_party/astc-encoder" EXCLUDE_FROM_ALL)
if(NOT TARGET astcenc-native-static AND TARGET ${_corona_astc_target})
    add_library(astcenc-native-static ALIAS ${_corona_astc_target})
endif()

set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL_PDB OFF CACHE BOOL "" FORCE)
if(APPLE)
    # The bundled zlib defines fdopen for old macOS SDKs, which conflicts with
    # current SDK headers. Use the system zlib instead on Apple platforms.
    set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)
else()
    set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
endif()
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT ON CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ASSIMP_IGNORE_GIT_HASH ON CACHE BOOL "" FORCE)
set(USE_STATIC_CRT OFF CACHE BOOL "" FORCE)
set(_corona_saved_cxx_flags "${CMAKE_CXX_FLAGS}")
if(MSVC)
    # Assimp adds /source-charset:utf-8 when CMAKE_CXX_FLAGS lacks /utf-8;
    # combined with the project-wide /utf-8 compile option MSVC rejects them
    # as incompatible (D8016). Make its own check see /utf-8.
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /utf-8")
endif()
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/assimp"
    "${CMAKE_BINARY_DIR}/third_party/assimp" EXCLUDE_FROM_ALL)
if(TARGET assimp)
    # The vendored pugixml config marks its classes as dllexport on Windows.
    # Those directives leak into every DLL that links static Assimp (including
    # the C ABI-only corona_sdk). Keep pugixml internal to the static library.
    target_compile_definitions(assimp PRIVATE PUGIXML_CLASS= PUGIXML_FUNCTION=)
endif()
if(MSVC)
    set(CMAKE_CXX_FLAGS "${_corona_saved_cxx_flags}")
endif()
unset(_corona_saved_cxx_flags)

set(NB_CREATE_INSTALL_RULES OFF CACHE BOOL "" FORCE)
set(NB_USE_SUBMODULE_DEPS ON CACHE BOOL "" FORCE)
set(NB_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/nanobind"
    "${CMAKE_BINARY_DIR}/third_party/nanobind" EXCLUDE_FROM_ALL)

corona_third_party_require("enet/CMakeLists.txt")
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/enet"
    "${CMAKE_BINARY_DIR}/third_party/enet" EXCLUDE_FROM_ALL)
# Upstream enet only sets a directory-scoped include path; consumers in other
# directories need it on the target itself.
target_include_directories(enet PUBLIC "${CORONA_THIRD_PARTY_DIR}/enet/include")
if(NOT TARGET enet::enet)
    add_library(enet::enet ALIAS enet)
endif()

# Tracy is header-plus-one-TU. Build only the client so no profiler GUI/server
# targets appear, and keep the target lazy: nothing links it right now.
if(NOT TARGET Tracy::TracyClient)
    add_library(corona_tracy STATIC "${CORONA_THIRD_PARTY_DIR}/tracy/public/TracyClient.cpp")
    target_include_directories(corona_tracy PUBLIC "${CORONA_THIRD_PARTY_DIR}/tracy/public")
    target_compile_features(corona_tracy PUBLIC cxx_std_11)
    target_compile_definitions(corona_tracy PUBLIC TRACY_ENABLE TRACY_ON_DEMAND)
    target_link_libraries(corona_tracy PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    if(WIN32)
        target_link_libraries(corona_tracy PUBLIC ws2_32 dbghelp)
    endif()
    add_library(Tracy::TracyClient ALIAS corona_tracy)
endif()

# ------------------------------------------------------------------------------
# Static assertions for the names used by the engine CMake graph
# ------------------------------------------------------------------------------
corona_require_target(ktm::ktm "ktm")
corona_require_target(fmt::fmt "fmt")
corona_require_target(xxHash::xxhash "xxhash")
corona_require_target(quill::quill "quill")
corona_require_target(assimp::assimp "assimp")
corona_require_target(SDL3::SDL3-static "sdl")
corona_require_target(corona::imgui "imgui")
corona_require_target(nlohmann_json::nlohmann_json "nlohmann_json")
corona_require_target(meshoptimizer "meshoptimizer")
corona_require_target(astcenc-native-static "astc-encoder")
corona_require_target(EnTT::EnTT "entt")
corona_require_target(volk::volk "volk")
corona_require_target(Vulkan::Headers "vulkan-headers")
corona_require_target(Vulkan::Loader "vulkan-loader")
corona_require_target(GPUOpen::VulkanMemoryAllocator "vulkan-memory-allocator")
corona_require_target(SPIRV-Tools-link "spirv-tools")
corona_require_target(glfw "glfw")
corona_require_target(enet::enet "enet")
corona_require_target(tinybvh::tinybvh "tinybvh")
corona_require_target(tinyexr::tinyexr "tinyexr")
corona_require_target(stb::stb "stb")
corona_require_target(miniaudio::miniaudio "miniaudio")

# ------------------------------------------------------------------------------
# Horizon package (consumes the installed standalone CMake package)
# ------------------------------------------------------------------------------
set(VulkanHeaders_DIR "${CORONA_THIRD_PARTY_PACKAGE_DIR}/VulkanHeaders" CACHE PATH "" FORCE)
set(tinybvh_DIR "${CORONA_THIRD_PARTY_PACKAGE_DIR}/tinybvh" CACHE PATH "" FORCE)
list(APPEND CMAKE_PREFIX_PATH "${CORONA_THIRD_PARTY_PACKAGE_DIR}/tinybvh")
include(corona_horizon_workspace)
corona_add_horizon_workspace()

corona_require_target(Horizon::Horizon "Horizon package")

message(STATUS "[3rdparty] third_party submodule targets loaded")
