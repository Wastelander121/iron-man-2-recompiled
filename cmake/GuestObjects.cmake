# Compile settings of recompiled guest code, shared by the game and the compile check in the tests.
function(im2_add_guest_objects target_name guest_dir)
    add_library(${target_name} OBJECT EXCLUDE_FROM_ALL ${ARGN})
    # Recompiled code works on guest memory, not on host stack buffers, so it keeps its own code generation.
    get_target_property(_options ${target_name} COMPILE_OPTIONS)
    if(IM2_STACK_PROTECTOR AND _options)
        list(REMOVE_ITEM _options "${IM2_STACK_PROTECTOR}")
        set_property(TARGET ${target_name} PROPERTY COMPILE_OPTIONS "${_options}")
    endif()
    target_include_directories(${target_name} PRIVATE "${guest_dir}")
    target_link_libraries(${target_name} PRIVATE im2::sdk)
    rexglue_apply_target_settings(${target_name})
    target_precompile_headers(${target_name} PRIVATE "${guest_dir}/iron_man_2_pch.h")
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /EHa)
    elseif(WIN32 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target_name} PRIVATE -fasync-exceptions -gline-tables-only)
    else()
        # The SDK's own options for generated code: the unwind tables and the per-configuration debug info and
        # optimization it ships. On the target, so the PCH and every file agree.
        rexglue_recomp_options(_im2_recomp_options _im2_recomp_optimized)
        target_compile_options(${target_name} PRIVATE ${_im2_recomp_options})
    endif()
endfunction()
