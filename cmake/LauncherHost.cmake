add_library(iron_man_2_host_source OBJECT EXCLUDE_FROM_ALL src/launcher_host.cpp)
target_link_libraries(iron_man_2_host_source PRIVATE iron_man_2_launcher)

add_executable(iron_man_2 WIN32 EXCLUDE_FROM_ALL)
target_link_libraries(iron_man_2 PRIVATE iron_man_2_host_source iron_man_2_launcher)

set(_sdk_stamp "${IM2_SDK_RUNTIME_STAMP}")
file(GLOB _runtime_patches CONFIGURE_DEPENDS "${IM2_PATCH_DIR}/*.patch")
if(WIN32)
    list(FILTER _runtime_patches EXCLUDE REGEX "[.]linux[.]patch$")
else()
    list(FILTER _runtime_patches EXCLUDE REGEX "[.]windows[.]patch$")
endif()
file(GLOB _runtime_modules CONFIGURE_DEPENDS "${IM2_SDK_DIR}/bin/rex*${CMAKE_SHARED_LIBRARY_SUFFIX}"
    "${IM2_SDK_DIR}/lib/librex*${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(_runtime_inputs ${_runtime_patches} ${_runtime_modules}
    "${IM2_PATCH_DIR}/baseline.env"
    "${PROJECT_SOURCE_DIR}/tools/build-common.ps1"
    "${PROJECT_SOURCE_DIR}/tools/rexruntime-patch.ps1"
    "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.ps1"
    "${IM2_SDK_DIR}/bin/rexglue${CMAKE_EXECUTABLE_SUFFIX}")

if(WIN32)
    target_link_libraries(iron_man_2 PRIVATE iron_man_2_app_icon)
    im2_add_version_resource(iron_man_2 "Iron Man 2 Recompiled")
    set(_host_manifest "${PROJECT_SOURCE_DIR}/packaging/windows/iron_man_2.manifest")
    target_link_options(iron_man_2 PRIVATE "LINKER:/MANIFESTINPUT:${_host_manifest}")
    set_property(TARGET iron_man_2 APPEND PROPERTY LINK_DEPENDS "${_host_manifest}")
    find_program(_im2_powershell NAMES powershell REQUIRED)
    set(_runtime_check "${CMAKE_COMMAND}" -E env --unset=PSModulePath
        "${_im2_powershell}" -NoProfile -ExecutionPolicy Bypass -File
        "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.ps1" -Check -SdkDir "${IM2_REXGLUE_SDK_DIR}" -Config $<CONFIG>)
    set(_staged_option -Staged)
else()
    find_program(_im2_bash NAMES bash REQUIRED)
    set(_runtime_check "${_im2_bash}" "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.sh"
        --check "${IM2_REXGLUE_SDK_DIR}" --config $<CONFIG>)
    set(_staged_option --staged)
endif()

include(cmake/ReXGlueGuest.cmake)
rexglue_setup_target(iron_man_2)

set(_runtime_verified "${CMAKE_CURRENT_BINARY_DIR}/iron_man_2-runtime.verified")
add_custom_command(OUTPUT "${_runtime_verified}"
    COMMAND ${_runtime_check}
    COMMAND "${CMAKE_COMMAND}" -E touch "${_runtime_verified}"
    DEPENDS "${_sdk_stamp}" ${_runtime_inputs} VERBATIM)
add_custom_target(iron_man_2_runtime_check DEPENDS "${_runtime_verified}")
add_dependencies(iron_man_2 iron_man_2_runtime_check)

# The SDK modules are staged beside the program by rexglue_configure_target; the verified stamp and the shipped config
# follow, and the staged set is checked against the installed one.
set(_config_file "${PROJECT_SOURCE_DIR}/config/iron_man_2.toml")
add_custom_target(iron_man_2_ready
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_sdk_stamp}" "${_config_file}" "$<TARGET_FILE_DIR:iron_man_2>"
    COMMAND ${_runtime_check} ${_staged_option} "$<TARGET_FILE_DIR:iron_man_2>"
    DEPENDS iron_man_2 iron_man_2_runtime_check VERBATIM)
if(WIN32)
    add_dependencies(iron_man_2_ready trg-updater)
endif()
