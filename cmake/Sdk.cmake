# The ReXGlue SDK the active patch stack pins (patches/rexglue-sdk-stack.env and its baseline.env). tools/build-patched-rexruntime
# checks the installed files against the same baseline, and changing the stack reconfigures.
set(_im2_stack_file "${PROJECT_SOURCE_DIR}/patches/rexglue-sdk-stack.env")
file(STRINGS "${_im2_stack_file}" _im2_stack_line REGEX "^ACTIVE_SDK_STACK=")
string(REGEX REPLACE "^ACTIVE_SDK_STACK=([^\r\n]*).*" "\\1" IM2_SDK_STACK "${_im2_stack_line}")
set(IM2_PATCH_DIR "${PROJECT_SOURCE_DIR}/patches/${IM2_SDK_STACK}")
set(_im2_baseline_file "${IM2_PATCH_DIR}/baseline.env")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_im2_stack_file}" "${_im2_baseline_file}")
foreach(_key IN ITEMS SDK_VERSION SDK_COMMIT SDK_PACKAGE_VERSION SDK_WINDOWS_MODULES SDK_RELEASE_OMITS)
    file(STRINGS "${_im2_baseline_file}" _im2_line REGEX "^${_key}=")
    string(REGEX REPLACE "^${_key}=([^\r\n]*).*" "\\1" IM2_${_key} "${_im2_line}")
endforeach()
# The Release DLLs beside iron_man_2.exe, as tools/rexruntime-patch.ps1 (Get-RuntimeDllNames) derives them.
set(IM2_RELEASE_RUNTIME_DLLS)
string(REPLACE "," ";" _im2_modules "${IM2_SDK_WINDOWS_MODULES}")
string(REPLACE "," ";" _im2_omits "${IM2_SDK_RELEASE_OMITS}")
foreach(_im2_module IN LISTS _im2_modules)
    string(STRIP "${_im2_module}" _im2_module)
    if(_im2_module AND NOT _im2_module IN_LIST _im2_omits)
        list(APPEND IM2_RELEASE_RUNTIME_DLLS "${_im2_module}.dll")
    endif()
endforeach()
string(SUBSTRING "${IM2_SDK_COMMIT}" 0 12 _im2_commit_short)
set(IM2_SDK_SOURCE_DIR "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-${IM2_SDK_VERSION}-${_im2_commit_short}")
set(IM2_SDK_SOURCE_DIR_OVERRIDE "" CACHE PATH "A Windows-patched ReXGlue source tree for the tests, when this checkout's own is the Linux-patched one")
if(IM2_SDK_SOURCE_DIR_OVERRIDE)
    set(IM2_SDK_SOURCE_DIR "${IM2_SDK_SOURCE_DIR_OVERRIDE}")
endif()

if(WIN32)
    set(IM2_SDK_DIR "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64")
else()
    set(IM2_SDK_DIR "${PROJECT_SOURCE_DIR}/tools/rexglue/linux-amd64")
endif()
set(IM2_REXGLUE_SDK_DIR "" CACHE PATH "ReXGlue SDK prefix, tools/rexglue/<platform> when empty")
if(IM2_REXGLUE_SDK_DIR)
    set(IM2_SDK_DIR "${IM2_REXGLUE_SDK_DIR}")
endif()
list(APPEND CMAKE_PREFIX_PATH "${IM2_SDK_DIR}")
find_package(rexglue REQUIRED CONFIG PATHS "${IM2_SDK_DIR}" NO_DEFAULT_PATH)
# Upstream takes the package version from the tags of its source checkout: the release tag or the floor.
set(_im2_sdk_versions "${IM2_SDK_VERSION}" "${IM2_SDK_PACKAGE_VERSION}")
if(NOT rexglue_VERSION IN_LIST _im2_sdk_versions)
    message(FATAL_ERROR "ReXGlue ${rexglue_VERSION} in ${IM2_SDK_DIR} is not the pinned ${IM2_SDK_VERSION} SDK.")
endif()
set(IM2_REXGLUE_SDK_DIR "${IM2_SDK_DIR}")

# rex::hid, rex::ui and rex::filesystem are runtime-loaded modules the package ships without an import library. The
# program calls into them directly, so it links the import libraries the patched install adds.
function(im2_add_sdk_import name)
    add_library(im2::rex${name} SHARED IMPORTED)
    if(WIN32)
        set_target_properties(im2::rex${name} PROPERTIES
            IMPORTED_CONFIGURATIONS "RELEASE;RELWITHDEBINFO;DEBUG"
            IMPORTED_IMPLIB_RELEASE "${IM2_SDK_DIR}/lib/rex${name}.lib"
            IMPORTED_IMPLIB_RELWITHDEBINFO "${IM2_SDK_DIR}/lib/rex${name}rd.lib"
            IMPORTED_IMPLIB_DEBUG "${IM2_SDK_DIR}/lib/rex${name}d.lib"
            IMPORTED_LOCATION_RELEASE "${IM2_SDK_DIR}/bin/rex${name}.dll"
            IMPORTED_LOCATION_RELWITHDEBINFO "${IM2_SDK_DIR}/bin/rex${name}rd.dll"
            IMPORTED_LOCATION_DEBUG "${IM2_SDK_DIR}/bin/rex${name}d.dll")
    else()
        set_target_properties(im2::rex${name} PROPERTIES
            IMPORTED_CONFIGURATIONS "RELEASE;RELWITHDEBINFO;DEBUG"
            IMPORTED_LOCATION_RELEASE "${IM2_SDK_DIR}/lib/librex${name}.so"
            IMPORTED_LOCATION_RELWITHDEBINFO "${IM2_SDK_DIR}/lib/librex${name}rd.so"
            IMPORTED_LOCATION_DEBUG "${IM2_SDK_DIR}/lib/librex${name}d.so")
    endif()
endfunction()
im2_add_sdk_import(hid)
im2_add_sdk_import(ui)
im2_add_sdk_import(filesystem)
im2_add_sdk_import(apu)
im2_add_sdk_import(gpu)

# What the port's code links: the SDK, the modules it calls into, and the SDL3 library the runtime's input driver loads.
add_library(im2_sdk INTERFACE)
target_link_libraries(im2_sdk INTERFACE rex::sdk im2::rexhid im2::rexui im2::rexfilesystem im2::rexapu im2::rexgpu
    SDL3::SDL3-shared)
add_library(im2::sdk ALIAS im2_sdk)

set(IM2_SDK_RUNTIME_STAMP "${IM2_SDK_DIR}/rexruntime-patch.txt")

# ReXGlue no longer installs toml++; the port keeps a copy of the revision the SDK pins.
include_directories(SYSTEM "${PROJECT_SOURCE_DIR}/third_party/tomlplusplus/include")
