option(IM2_REQUIRE_GUEST "Require verified locally recompiled guest sources" OFF)

function(im2_configure_guest_host target_name fingerprint)
    target_compile_definitions(${target_name} PRIVATE IM2_HAS_GUEST=1
        "IM2_RUNTIME_FINGERPRINT=\"${fingerprint}\"")
endfunction()

function(rexglue_setup_target target_name)
    rexglue_configure_target(${target_name} ${ARGN})
    if(NOT WIN32)
        if(IM2_REQUIRE_GUEST)
            message(FATAL_ERROR "The verified guest build currently requires the Windows codegen workflow.")
        endif()
        return()
    endif()

    set(_stamp "${PROJECT_SOURCE_DIR}/generated/codegen-inputs.stamp")
    file(GLOB _present CONFIGURE_DEPENDS "${_stamp}")
    if(NOT _present)
        if(IM2_REQUIRE_GUEST)
            message(FATAL_ERROR "Verified guest sources are missing. Run tools/codegen.ps1 first.")
        endif()
        message(STATUS "Iron Man 2 launcher preview. Run tools/codegen.ps1 to add the guest.")
        return()
    endif()

    set(_sdk_stamp "${IM2_REXGLUE_SDK_DIR}/rexruntime-patch.txt")
    set(_guest_dir "${PROJECT_SOURCE_DIR}/generated/default")
    set(_check "${CMAKE_COMMAND}" -E env --unset=PSModulePath
        "${_im2_powershell}" -NoProfile -ExecutionPolicy Bypass -File
        "${PROJECT_SOURCE_DIR}/tools/codegen.ps1" -Check -SdkDir "${IM2_REXGLUE_SDK_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_stamp}" "${_sdk_stamp}")
    file(STRINGS "${_sdk_stamp}" _fingerprint REGEX "^inputs_sha256=[0-9a-f]+$")
    string(REPLACE "inputs_sha256=" "" _fingerprint "${_fingerprint}")
    include("${_guest_dir}/sources.cmake")

    file(STRINGS "${_stamp}" _records REGEX "^[0-9a-f]+  [A-Za-z0-9_./-]+$")
    set(_guest_inputs)
    foreach(_record IN LISTS _records)
        string(REGEX REPLACE "^[0-9a-f]+  " "" _file "${_record}")
        if(_file MATCHES "^(iron_man_2_(init|register|pch|funcs|recomp)[.].*|sources[.]cmake|codegen[.](partition[.]json|mmio[.]json|stamp|build[.]stamp))$")
            list(APPEND _guest_inputs "${_guest_dir}/${_file}")
        else()
            list(APPEND _guest_inputs "${PROJECT_SOURCE_DIR}/${_file}")
        endif()
    endforeach()
    set(_guest_verified "${CMAKE_CURRENT_BINARY_DIR}/${target_name}-guest.verified")
    add_custom_command(OUTPUT "${_guest_verified}"
        COMMAND ${_check}
        COMMAND "${CMAKE_COMMAND}" -E touch "${_guest_verified}"
        DEPENDS "${_stamp}" "${_sdk_stamp}" ${_guest_inputs} ${_runtime_inputs}
            "${PROJECT_SOURCE_DIR}/src/game_manifest.h"
            "${PROJECT_SOURCE_DIR}/tools/codegen.ps1" "${PROJECT_SOURCE_DIR}/tools/codegen-inputs.ps1"
        VERBATIM)
    add_custom_target(${target_name}_guest_check DEPENDS "${_guest_verified}")
    add_library(${target_name}_recomp OBJECT EXCLUDE_FROM_ALL ${GENERATED_SOURCES})
    add_dependencies(${target_name}_recomp ${target_name}_guest_check)
    target_include_directories(${target_name}_recomp PRIVATE "${_guest_dir}")
    target_link_libraries(${target_name}_recomp PRIVATE im2::sdk)
    rexglue_apply_target_settings(${target_name}_recomp)
    target_precompile_headers(${target_name}_recomp PRIVATE "${_guest_dir}/iron_man_2_pch.h")
    if(MSVC)
        target_compile_options(${target_name}_recomp PRIVATE /EHa)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target_name}_recomp PRIVATE -fasync-exceptions -gline-tables-only)
    endif()
    target_link_libraries(${target_name} PRIVATE ${target_name}_recomp)

    add_dependencies(${target_name}_host_source ${target_name}_guest_check)
    im2_configure_guest_host(${target_name}_host_source "${_fingerprint}")
endfunction()
