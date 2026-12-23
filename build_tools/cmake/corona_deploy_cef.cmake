# ==============================================================================
# corona_deploy_cef.cmake
#
# Purpose:
#   Copy the CEF runtime payload next to an executable. Run in script mode from
#   corona_install_cef_runtime() so the per-platform layout lives in one place:
#
#     cmake -DCEF_ROOT=<package> -DCEF_CONFIG=Release -DDEST=<exe dir> -P <this>
#
#   Layouts differ per platform:
#     Windows  Debug|Release DLLs plus the top-level Resources/ directory
#     Linux    Release/*.so, *.pak, icudtl.dat, chrome-sandbox, locales
#     macOS    Release/Chromium Embedded Framework.framework (resources inside)
# ==============================================================================

if(NOT DEFINED CEF_ROOT OR CEF_ROOT STREQUAL "")
    message(FATAL_ERROR "[Corona:CEF] CEF_ROOT is required")
endif()
if(NOT DEFINED DEST OR DEST STREQUAL "")
    message(FATAL_ERROR "[Corona:CEF] DEST is required")
endif()
if(NOT DEFINED CEF_CONFIG OR CEF_CONFIG STREQUAL "")
    set(CEF_CONFIG Release)
endif()

set(_config_dir "${CEF_ROOT}/${CEF_CONFIG}")
# Release, RelWithDebInfo and MinSizeRel use the Release runtime, matching the
# layout of the published CEF distributions.
if(NOT EXISTS "${_config_dir}")
    set(_config_dir "${CEF_ROOT}/Release")
endif()

# The engine pins a single locale (settings.locale = "zh-CN"), so only keep the
# packs that can be selected; en-US is CEF's documented fallback.
set(_kept_locales zh-CN en-US)

if(WIN32)
    set(_cef_files
        libcef.dll chrome_elf.dll d3dcompiler_47.dll dxcompiler.dll dxil.dll
        libEGL.dll libGLESv2.dll v8_context_snapshot.bin vk_swiftshader.dll
        vk_swiftshader_icd.json)
    set(_sources)
    foreach(_name IN LISTS _cef_files)
        if(EXISTS "${_config_dir}/${_name}")
            list(APPEND _sources "${_config_dir}/${_name}")
        endif()
    endforeach()
    if(_sources)
        file(COPY ${_sources} DESTINATION "${DEST}")
    endif()

    set(_res_dir "${CEF_ROOT}/Resources")
    if(IS_DIRECTORY "${_res_dir}")
        file(GLOB _resources "${_res_dir}/*")
        set(_kept)
        foreach(_entry IN LISTS _resources)
            get_filename_component(_entry_name "${_entry}" NAME)
            if(NOT _entry_name STREQUAL "locales")
                list(APPEND _kept "${_entry}")
            endif()
        endforeach()
        if(_kept)
            file(COPY ${_kept} DESTINATION "${DEST}")
        endif()
        set(_locale_sources)
        foreach(_locale IN LISTS _kept_locales)
            if(EXISTS "${_res_dir}/locales/${_locale}.pak")
                list(APPEND _locale_sources "${_res_dir}/locales/${_locale}.pak")
            endif()
        endforeach()
        if(_locale_sources)
            file(COPY ${_locale_sources} DESTINATION "${DEST}/locales")
        endif()
    endif()
elseif(APPLE)
    # macOS loads libcef from the framework at run time and derives the framework
    # path from the application bundle, so the executable has to live in a .app.
    # Chromium subprocesses also come from a helper app bundle, which is assembled
    # next to the framework. The engine's runtime directories stay next to the real
    # executable and are linked into Contents/MacOS so relative lookups still find
    # them.
    set(_framework "${_config_dir}/Chromium Embedded Framework.framework")
    if(NOT EXISTS "${_framework}")
        message(FATAL_ERROR "[Corona:CEF] framework not found: ${_framework}")
    endif()
    if(NOT DEFINED APP_NAME OR APP_NAME STREQUAL "")
        message(FATAL_ERROR "[Corona:CEF] APP_NAME is required on macOS")
    endif()

    set(_bundle "${DEST}/${APP_NAME}.app")
    set(_contents "${_bundle}/Contents")
    file(MAKE_DIRECTORY "${_contents}/MacOS" "${_contents}/Frameworks" "${_contents}/Resources")
    file(COPY "${_framework}" DESTINATION "${_contents}/Frameworks")

    set(_helper_name "${APP_NAME} Helper")
    set(_helper "${_contents}/Frameworks/${_helper_name}.app")
    file(MAKE_DIRECTORY "${_helper}/Contents/MacOS")
    file(WRITE "${_helper}/Contents/Info.plist"
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>${_helper_name}</string>
    <key>CFBundleIdentifier</key><string>com.corona.engine.helper</string>
    <key>CFBundleName</key><string>${_helper_name}</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleSignature</key><string>????</string>
    <key>CFBundleVersion</key><string>1.0</string>
    <key>LSMinimumSystemVersion</key><string>12.0</string>
    <key>LSUIElement</key><string>1</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
")
    if(DEFINED CEF_EXE AND EXISTS "${CEF_EXE}")
        get_filename_component(_exe_name "${CEF_EXE}" NAME)
        file(COPY "${CEF_EXE}" DESTINATION "${_helper}/Contents/MacOS")
        file(RENAME "${_helper}/Contents/MacOS/${_exe_name}"
             "${_helper}/Contents/MacOS/${_helper_name}")
    endif()

    file(WRITE "${_contents}/Info.plist"
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>${APP_NAME}</string>
    <key>CFBundleIdentifier</key><string>com.corona.engine</string>
    <key>CFBundleName</key><string>${APP_NAME}</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleSignature</key><string>????</string>
    <key>CFBundleVersion</key><string>1.0</string>
    <key>LSMinimumSystemVersion</key><string>12.0</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
")

    # The bundle carries a copy of the built binary: _NSGetExecutablePath has to
    # return a path inside the bundle for NSBundle to find the .app. The engine's
    # runtime directories are linked next to it so its relative lookups succeed.
    if(DEFINED CEF_EXE AND EXISTS "${CEF_EXE}")
        get_filename_component(_exe_name "${CEF_EXE}" NAME)
        file(COPY "${CEF_EXE}" DESTINATION "${_contents}/MacOS")
        if(NOT "${_exe_name}" STREQUAL "${APP_NAME}")
            file(RENAME "${_contents}/MacOS/${_exe_name}" "${_contents}/MacOS/${APP_NAME}")
        endif()
    endif()
    foreach(_item plugins assets CabbageEditor CoronaEngine.json)
        if(EXISTS "${DEST}/${_item}")
            file(CREATE_LINK "${DEST}/${_item}" "${_contents}/MacOS/${_item}" SYMBOLIC)
        endif()
    endforeach()
else()
    # Linux: libcef.so and the sandbox helper live in Release/, while the resource
    # files CEF reads (icudtl.dat, *.pak, locales) live in the package's shared
    # Resources/ directory, exactly like the Windows layout.
    set(_patterns
        "${_config_dir}/libcef.so"
        # libcef/ANGLE resolve this loader from their own $ORIGIN first.
        # Leaving it out makes the installed package fall back to an
        # unrelated system or process-wide Vulkan loader, which can fail
        # ANGLE initialization and crash Chromium's in-process GPU thread.
        "${_config_dir}/libvulkan.so.1"
        "${_config_dir}/chrome-sandbox"
        "${_config_dir}/libEGL.so"
        "${_config_dir}/libGLESv2.so"
        "${_config_dir}/libvk_swiftshader.so"
        "${_config_dir}/vk_swiftshader_icd.json"
        "${_config_dir}/v8_context_snapshot.bin")
    set(_sources)
    foreach(_pattern IN LISTS _patterns)
        if(EXISTS "${_pattern}")
            list(APPEND _sources "${_pattern}")
        endif()
    endforeach()

    set(_res_dir "${CEF_ROOT}/Resources")
    if(IS_DIRECTORY "${_res_dir}")
        file(GLOB _res_files "${_res_dir}/*.pak" "${_res_dir}/icudtl.dat")
        list(APPEND _sources ${_res_files})
    endif()

    if(_sources)
        file(COPY ${_sources} DESTINATION "${DEST}")
    endif()

    set(_locale_sources)
    foreach(_locale IN LISTS _kept_locales)
        if(EXISTS "${_res_dir}/locales/${_locale}.pak")
            list(APPEND _locale_sources "${_res_dir}/locales/${_locale}.pak")
        endif()
    endforeach()
    if(_locale_sources)
        file(COPY ${_locale_sources} DESTINATION "${DEST}/locales")
    endif()
endif()
