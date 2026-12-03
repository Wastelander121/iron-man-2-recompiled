add_library(iron_man_2_host_source OBJECT EXCLUDE_FROM_ALL src/launcher_host.cpp)
target_link_libraries(iron_man_2_host_source PRIVATE iron_man_2_launcher)

add_executable(iron_man_2 WIN32 EXCLUDE_FROM_ALL)
target_link_libraries(iron_man_2 PRIVATE iron_man_2_host_source iron_man_2_launcher)

set(_sdk_stamp "${IM2_REXGLUE_SDK_DIR}/rexruntime-patch.txt")
if(WIN32)
    set(_host_manifest "${PROJECT_SOURCE_DIR}/packaging/windows/iron_man_2.manifest")
    target_link_options(iron_man_2 PRIVATE "LINKER:/MANIFESTINPUT:${_host_manifest}")
    set_property(TARGET iron_man_2 APPEND PROPERTY LINK_DEPENDS "${_host_manifest}")
    find_program(_im2_powershell NAMES powershell REQUIRED)
    set(_runtime_check "${CMAKE_COMMAND}" -E env --unset=PSModulePath
        "${_im2_powershell}" -NoProfile -ExecutionPolicy Bypass -File
        "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.ps1" -Check -SdkDir "${IM2_REXGLUE_SDK_DIR}" -Config $<CONFIG>)
    set(_staged_option -Staged)
    file(GLOB _runtime_patches CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/patches/rexglue-sdk/*.patch")
    list(FILTER _runtime_patches EXCLUDE REGEX "[.]linux[.]patch$")
    set(_runtime_inputs ${_runtime_patches}
        "${PROJECT_SOURCE_DIR}/patches/rexglue-sdk/baseline.env"
        "${PROJECT_SOURCE_DIR}/tools/build-common.ps1"
        "${PROJECT_SOURCE_DIR}/tools/rexruntime-patch.ps1"
        "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.ps1"
        "${IM2_REXGLUE_SDK_DIR}/bin/rexglue.exe"
        "${IM2_REXGLUE_SDK_DIR}/bin/rexruntime.dll"
        "${IM2_REXGLUE_SDK_DIR}/bin/rexruntimerd.dll"
        "${IM2_REXGLUE_SDK_DIR}/bin/rexgpu-xenos.dll"
        "${IM2_REXGLUE_SDK_DIR}/bin/rexgpu-xenosrd.dll"
        "${IM2_REXGLUE_SDK_DIR}/lib/rexruntime.lib"
        "${IM2_REXGLUE_SDK_DIR}/lib/rexruntimerd.lib")
else()
    find_program(_im2_bash NAMES bash REQUIRED)
    set(_runtime_check "${_im2_bash}" "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.sh"
        --check "${IM2_REXGLUE_SDK_DIR}" --config $<CONFIG>)
    set(_staged_option --staged)
endif()

include(cmake/ReXGlueGuest.cmake)
rexglue_setup_target(iron_man_2 GPU_PLUGINS xenos)

if(WIN32)
    set(_runtime_verified "${CMAKE_CURRENT_BINARY_DIR}/iron_man_2-runtime.verified")
    add_custom_command(OUTPUT "${_runtime_verified}"
        COMMAND ${_runtime_check}
        COMMAND "${CMAKE_COMMAND}" -E touch "${_runtime_verified}"
        DEPENDS "${_sdk_stamp}" ${_runtime_inputs} VERBATIM)
    add_custom_target(iron_man_2_runtime_check DEPENDS "${_runtime_verified}")
    set(_stage_marker "${CMAKE_CURRENT_BINARY_DIR}/iron_man_2-stage.verified")
    set(_stage_dir "$<PATH:GET_PARENT_PATH,$<TARGET_FILE:iron_man_2>>")
    set(_suffix "$<$<CONFIG:RelWithDebInfo>:rd>$<$<CONFIG:Debug>:d>")
    set(_config_file "${PROJECT_SOURCE_DIR}/config/iron_man_2.toml")
    add_custom_command(OUTPUT "${_stage_marker}"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/rexruntime${_suffix}.dll"
            "${CMAKE_CURRENT_BINARY_DIR}/rexgpu-xenos${_suffix}.dll"
            "${CMAKE_CURRENT_BINARY_DIR}/rexruntime-patch.txt"
            "${CMAKE_CURRENT_BINARY_DIR}/iron_man_2.toml"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:rex::runtime>" "$<TARGET_FILE:rex::gpu-xenos>" "${_sdk_stamp}"
            "${_config_file}" "${_stage_dir}"
        COMMAND ${_runtime_check} ${_staged_option} "${_stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stage_marker}"
        DEPENDS "${_runtime_verified}" "$<TARGET_FILE:rex::runtime>"
            "$<TARGET_FILE:rex::gpu-xenos>" "${_sdk_stamp}" "${_config_file}" VERBATIM)
    add_custom_target(iron_man_2_ready DEPENDS "${_stage_marker}")
    add_dependencies(iron_man_2_ready trg-updater)
else()
    add_custom_target(iron_man_2_runtime_check COMMAND ${_runtime_check} VERBATIM)
    add_custom_target(iron_man_2_ready
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:rex::runtime>" "$<TARGET_FILE:rex::gpu-xenos>" "${_sdk_stamp}"
            "${PROJECT_SOURCE_DIR}/config/iron_man_2.toml" "$<TARGET_FILE_DIR:iron_man_2>"
        COMMAND ${_runtime_check} ${_staged_option} "$<TARGET_FILE_DIR:iron_man_2>"
        DEPENDS iron_man_2 VERBATIM)
endif()
add_dependencies(iron_man_2 iron_man_2_runtime_check)
