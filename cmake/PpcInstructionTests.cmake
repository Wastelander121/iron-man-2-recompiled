# PowerPC instruction tests: SDK and IM2 assembly fixtures pass through the installed rexglue recompiler
# (recompile-tests), the same code generator that produces the guest sources.

set(_ppc_tools "${IM2_SDK_SOURCE_DIR}/tools/binutils")
if(WIN32)
    set(_ppc_exe ".exe")
else()
    set(_ppc_exe "")
endif()
set(_ppc_as "${_ppc_tools}/powerpc-none-elf-as${_ppc_exe}")
set(_ppc_ld "${_ppc_tools}/powerpc-none-elf-ld${_ppc_exe}")
set(_ppc_nm "${_ppc_tools}/powerpc-none-elf-nm${_ppc_exe}")
set(_ppc_recompiler "${IM2_SDK_DIR}/bin/rexglue${_ppc_exe}")
foreach(_tool IN ITEMS _ppc_as _ppc_ld _ppc_nm _ppc_recompiler)
    if(NOT EXISTS "${${_tool}}")
        message(FATAL_ERROR "PowerPC instruction tests need ${${_tool}}")
    endif()
endforeach()
if(NOT WIN32)
    execute_process(COMMAND "${_ppc_as}" --version RESULT_VARIABLE _ppc_as_status OUTPUT_QUIET ERROR_QUIET)
    if(NOT _ppc_as_status EQUAL 0)
        message(STATUS "PowerPC instruction tests NOT RUN: ${_ppc_as} does not start here (the SDK's assembler needs "
            "glibc 2.34 or newer); they run on Windows and on newer Linux systems")
        return()
    endif()
endif()
if(NOT EXISTS "${IM2_SDK_SOURCE_DIR}/thirdparty/catch2/CMakeLists.txt")
    message(FATAL_ERROR "PowerPC instruction tests need Catch2 from ${IM2_SDK_SOURCE_DIR}/thirdparty/catch2")
endif()

# The Windows binutils are Cygwin builds.
function(_im2_ppc_tool_path path out)
    if(WIN32 AND path MATCHES "^([A-Za-z]):(.*)$")
        string(TOLOWER "${CMAKE_MATCH_1}" _drive)
        set(${out} "/cygdrive/${_drive}${CMAKE_MATCH_2}" PARENT_SCOPE)
    else()
        set(${out} "${path}" PARENT_SCOPE)
    endif()
endfunction()

set(_ppc_sdk_fixtures instr_srad instr_sraw instr_sradi instr_srawi instr_fctixz instr_vcmpxxfp instr_vcmpxxfp128)
file(GLOB _ppc_im2_fixtures CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/ppc/asm/*.s")
list(SORT _ppc_im2_fixtures)
set(_ppc_fixtures)
foreach(_name IN LISTS _ppc_sdk_fixtures)
    list(APPEND _ppc_fixtures "${IM2_SDK_SOURCE_DIR}/tests/ppc/asm/${_name}.s")
endforeach()
list(APPEND _ppc_fixtures ${_ppc_im2_fixtures})

set(_ppc_dir "${CMAKE_CURRENT_BINARY_DIR}/ppc_instruction_tests")
set(_ppc_outputs)
foreach(_fixture IN LISTS _ppc_fixtures)
    get_filename_component(_name "${_fixture}" NAME_WE)
    set(_asm "${_ppc_dir}/asm/${_name}.s")
    set(_obj "${_ppc_dir}/obj/${_name}.o")
    set(_bin "${_ppc_dir}/bin/${_name}.bin")
    set(_map "${_ppc_dir}/bin/${_name}.map")
    configure_file("${_fixture}" "${_asm}" COPYONLY)
    _im2_ppc_tool_path("${_asm}" _asm_t)
    _im2_ppc_tool_path("${_obj}" _obj_t)
    _im2_ppc_tool_path("${_bin}" _bin_t)
    add_custom_command(OUTPUT "${_obj}"
        COMMAND "${_ppc_as}" -a32 -be -mregnames -mpower7 -maltivec -mvsx -mvmx128 -R -o "${_obj_t}" "${_asm_t}"
        DEPENDS "${_asm}" VERBATIM)
    add_custom_command(OUTPUT "${_bin}"
        COMMAND "${_ppc_ld}" -A powerpc:common32 -melf32ppc -EB -nostdlib --oformat=binary
            -Ttext=0x82010000 -e 0x82010000 -o "${_bin_t}" "${_obj_t}"
        DEPENDS "${_obj}" VERBATIM)
    add_custom_command(OUTPUT "${_map}"
        COMMAND "${_ppc_nm}" --numeric-sort "${_obj_t}" > "${_map}"
        DEPENDS "${_obj}" VERBATIM)
    list(APPEND _ppc_outputs "${_bin}" "${_map}")
endforeach()
file(MAKE_DIRECTORY "${_ppc_dir}/obj" "${_ppc_dir}/bin" "${_ppc_dir}/generated")

set(_ppc_case_files 8)
set(_ppc_generated "${_ppc_dir}/generated/ppc_test_functions.cpp")
foreach(_index RANGE 0 7)
    list(APPEND _ppc_generated "${_ppc_dir}/generated/ppc_test_cases_${_index}.cpp")
endforeach()
add_custom_command(OUTPUT ${_ppc_generated} "${_ppc_dir}/generated/ppc_test_decls.h" "${_ppc_dir}/generated/ppc_config.h"
    COMMAND "${_ppc_recompiler}" recompile-tests "--output=${_ppc_dir}/generated"
        "--bin-dir=${_ppc_dir}/bin" "--asm-dir=${_ppc_dir}/asm" "--case-files=${_ppc_case_files}"
    DEPENDS ${_ppc_outputs} "${_ppc_recompiler}" VERBATIM)

if(NOT TARGET Catch2::Catch2WithMain)
    add_subdirectory("${IM2_SDK_SOURCE_DIR}/thirdparty/catch2" "${CMAKE_CURRENT_BINARY_DIR}/catch2" EXCLUDE_FROM_ALL SYSTEM)
endif()

add_executable(iron_man_2_ppc_instruction_tests ${_ppc_generated})
target_include_directories(iron_man_2_ppc_instruction_tests PRIVATE "${_ppc_dir}/generated")
target_link_libraries(iron_man_2_ppc_instruction_tests PRIVATE im2::sdk Catch2::Catch2WithMain)
target_compile_options(iron_man_2_ppc_instruction_tests PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS
    -msse4.1 -mssse3)
add_test(NAME iron_man_2_ppc_instruction_tests COMMAND iron_man_2_ppc_instruction_tests)
set_tests_properties(iron_man_2_ppc_instruction_tests PROPERTIES LABELS "cpu-runtime;ppc" TIMEOUT 120)
