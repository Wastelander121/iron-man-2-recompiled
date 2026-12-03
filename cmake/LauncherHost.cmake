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
else()
    find_program(_im2_bash NAMES bash REQUIRED)
    set(_runtime_check "${_im2_bash}" "${PROJECT_SOURCE_DIR}/tools/build-patched-rexruntime.sh"
        --check "${IM2_REXGLUE_SDK_DIR}" --config $<CONFIG>)
    set(_staged_option --staged)
endif()

include(cmake/ReXGlueGuest.cmake)
rexglue_setup_target(iron_man_2 GPU_PLUGINS xenos)

add_custom_target(iron_man_2_runtime_check COMMAND ${_runtime_check} VERBATIM)
add_dependencies(iron_man_2 iron_man_2_runtime_check)

add_custom_target(iron_man_2_ready
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:rex::runtime>" "$<TARGET_FILE:rex::gpu-xenos>" "${_sdk_stamp}"
        "${PROJECT_SOURCE_DIR}/config/iron_man_2.toml" "$<TARGET_FILE_DIR:iron_man_2>"
    COMMAND ${_runtime_check} ${_staged_option} "$<TARGET_FILE_DIR:iron_man_2>"
    DEPENDS iron_man_2
    VERBATIM)
if(WIN32)
    add_dependencies(iron_man_2_ready trg-updater)
endif()
