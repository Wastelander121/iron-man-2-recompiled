cmake_minimum_required(VERSION 3.25)
project(iron_man_2 VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    set(IM2_SDK_DIR "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64")
else()
    set(IM2_SDK_DIR "${PROJECT_SOURCE_DIR}/tools/rexglue/linux-amd64")
endif()
list(APPEND CMAKE_PREFIX_PATH "${IM2_SDK_DIR}")
find_package(rexglue 0.10.0 EXACT REQUIRED CONFIG PATHS "${IM2_SDK_DIR}" NO_DEFAULT_PATH)

find_package(Threads REQUIRED)
add_library(iron_man_2_installer STATIC
    src/content_fs.cpp
    src/game_files.cpp
    src/xdvdfs.cpp)
target_include_directories(iron_man_2_installer PUBLIC src)
target_link_libraries(iron_man_2_installer PRIVATE Threads::Threads)

# Session, crash and diagnostics code shared by the launcher and its headless tests.
add_library(iron_man_2_common_core STATIC
    src/crash_report.cpp
    src/crash_dump.cpp
    src/diagnostics.cpp
    src/hang_report.cpp
    src/lifecycle.cpp
    src/log_path.cpp
    src/log_retention.cpp
    src/log_scrubber.cpp
    src/online/identity.cpp
    src/online/random.cpp
    src/system_info.cpp
    src/updater/sha256.cpp
    src/updater/update_paths.cpp)
target_include_directories(iron_man_2_common_core PUBLIC src)
target_link_libraries(iron_man_2_common_core PUBLIC rex::runtime PRIVATE Threads::Threads)
target_compile_definitions(iron_man_2_common_core PRIVATE "IM2_BUILD_CONFIG=\"$<CONFIG>\"")
if(WIN32)
    target_link_libraries(iron_man_2_common_core PRIVATE bcrypt)
endif()

add_library(iron_man_2_common_logging STATIC
    src/active_log.cpp
    src/hang_watchdog.cpp
    src/log_filter.cpp
    src/report_history.cpp
    src/session_lifecycle.cpp
    src/session_log.cpp)
target_link_libraries(iron_man_2_common_logging PUBLIC iron_man_2_common_core rex::runtime
    PRIVATE spdlog::spdlog fmt::fmt Threads::Threads)
if(WIN32)
    target_link_libraries(iron_man_2_common_logging PRIVATE dbghelp)
endif()

add_executable(iron_man_2_prepare_xex EXCLUDE_FROM_ALL tools/prepare-xex.cpp)
target_link_libraries(iron_man_2_prepare_xex PRIVATE iron_man_2_installer)
if(MINGW)
    target_link_options(iron_man_2_prepare_xex PRIVATE -municode)
endif()

add_executable(dump_xex_image EXCLUDE_FROM_ALL
    tools/xex-dump/dump-xex-image.cpp
    tools/xex-dump/rijndael-alg-fst.c
    tools/xex-dump/mspack/lzxd.c)
target_include_directories(dump_xex_image PRIVATE tools/xex-dump/mspack)

option(IM2_BUILD_LAUNCHER "Configure the ReXGlue/TRG launcher library" OFF)
if(IM2_BUILD_LAUNCHER)
    include(cmake/Launcher.cmake)
    include(cmake/LauncherHost.cmake)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(iron_man_2_installer_tests tests/installer_tests.cpp)
    target_link_libraries(iron_man_2_installer_tests PRIVATE iron_man_2_installer Threads::Threads)
    add_test(NAME iron_man_2_installer_tests COMMAND iron_man_2_installer_tests)
    set_tests_properties(iron_man_2_installer_tests PROPERTIES LABELS "installer;xdvdfs" TIMEOUT 90)

    file(GLOB _test_icons CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/assets/launcher/icons/*.svg")
    list(SORT _test_icons)
    set(_test_icon_list "${CMAKE_CURRENT_BINARY_DIR}/icon_tests/page_icons.txt")
    set(_test_icon_code "${CMAKE_CURRENT_BINARY_DIR}/icon_tests/page_icon_data.cpp")
    file(CONFIGURE OUTPUT "${_test_icon_list}" CONTENT "${_test_icons}")
    add_custom_command(OUTPUT "${_test_icon_code}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT_LIST=${_test_icon_list}" "-DOUTPUT=${_test_icon_code}"
            -DSYMBOL=kPageIconFiles -P "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
        DEPENDS "${_test_icon_list}" ${_test_icons} "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
        VERBATIM)
    add_executable(iron_man_2_icon_tests tests/page_icon_tests.cpp src/page_icons.cpp "${_test_icon_code}")
    target_include_directories(iron_man_2_icon_tests PRIVATE src)
    add_test(NAME iron_man_2_icon_tests COMMAND iron_man_2_icon_tests)
    set_tests_properties(iron_man_2_icon_tests PROPERTIES LABELS "launcher;icons" TIMEOUT 60)

    add_executable(iron_man_2_gate_tests tests/launcher_gate_tests.cpp)
    target_link_libraries(iron_man_2_gate_tests PRIVATE iron_man_2_installer)
    add_test(NAME iron_man_2_gate_tests COMMAND iron_man_2_gate_tests)
    set_tests_properties(iron_man_2_gate_tests PROPERTIES LABELS "launcher;gate" TIMEOUT 60)

    add_executable(iron_man_2_offline_save_tests tests/offline_save_tests.cpp)
    target_include_directories(iron_man_2_offline_save_tests PRIVATE src tests "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_compile_definitions(iron_man_2_offline_save_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_offline_save_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_offline_save_tests COMMAND iron_man_2_offline_save_tests)
    set_tests_properties(iron_man_2_offline_save_tests PROPERTIES LABELS "offline-save;profile;achievement" TIMEOUT 60)

    add_executable(iron_man_2_physical_heap_stress tests/physical_heap_stress.cpp)
    target_include_directories(iron_man_2_physical_heap_stress PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    if(MSVC)
        target_compile_options(iron_man_2_physical_heap_stress PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_physical_heap_stress PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_physical_heap_stress COMMAND iron_man_2_physical_heap_stress)
    set_tests_properties(iron_man_2_physical_heap_stress PROPERTIES LABELS "physical-heap;runtime-memory" TIMEOUT 120)

    add_executable(iron_man_2_gpu_stability_tests tests/gpu_stability_tests.cpp)
    target_include_directories(iron_man_2_gpu_stability_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_link_libraries(iron_man_2_gpu_stability_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_gpu_stability_tests COMMAND iron_man_2_gpu_stability_tests)
    set_tests_properties(iron_man_2_gpu_stability_tests PROPERTIES LABELS "gpu-stability" TIMEOUT 120)

    add_executable(iron_man_2_gpu_performance_tests tests/gpu_performance_tests.cpp)
    target_include_directories(iron_man_2_gpu_performance_tests PRIVATE tests "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include"
        "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_compile_definitions(iron_man_2_gpu_performance_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\""
        "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\""
        "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::runtime>\"")
    target_link_libraries(iron_man_2_gpu_performance_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_gpu_performance_tests COMMAND iron_man_2_gpu_performance_tests)
    set_tests_properties(iron_man_2_gpu_performance_tests PROPERTIES LABELS "gpu-performance" TIMEOUT 180)

    add_executable(iron_man_2_audio_xma_tests tests/audio_xma_tests.cpp)
    target_include_directories(iron_man_2_audio_xma_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_compile_options(iron_man_2_audio_xma_tests PRIVATE -mssse3)
    target_link_libraries(iron_man_2_audio_xma_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_audio_xma_tests COMMAND iron_man_2_audio_xma_tests)
    set_tests_properties(iron_man_2_audio_xma_tests PROPERTIES LABELS "audio-xma" TIMEOUT 120)

    add_executable(iron_man_2_cpu_runtime_tests tests/cpu_runtime_tests.cpp tests/cpu_runtime_guest_lock.cpp)
    target_include_directories(iron_man_2_cpu_runtime_tests PRIVATE tests "${PROJECT_SOURCE_DIR}/generated/default"
        "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_link_libraries(iron_man_2_cpu_runtime_tests PRIVATE rex::runtime Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_cpu_runtime_tests)
    add_test(NAME iron_man_2_cpu_runtime_tests COMMAND iron_man_2_cpu_runtime_tests)
    set_tests_properties(iron_man_2_cpu_runtime_tests PROPERTIES LABELS "cpu-runtime" TIMEOUT 180)

    include(cmake/PpcInstructionTests.cmake)

    # Every crash-diagnostics test runs headless and writes only inside its own temporary directory.
    function(im2_add_diagnostics_test name)
        add_executable(${name} ${ARGN})
        target_include_directories(${name} PRIVATE tests)
        target_compile_definitions(${name} PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
        if(MSVC)
            target_compile_options(${name} PRIVATE /utf-8)
        endif()
        target_link_libraries(${name} PRIVATE iron_man_2_common_logging iron_man_2_common_core Threads::Threads)
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES LABELS "crash-diagnostics" TIMEOUT 120)
        set_property(DIRECTORY APPEND PROPERTY IM2_DIAGNOSTICS_TESTS ${name})
    endfunction()

    im2_add_diagnostics_test(iron_man_2_crash_diagnostics_tests tests/crash_diagnostics_tests.cpp)
    im2_add_diagnostics_test(iron_man_2_session_log_tests tests/session_log_tests.cpp)
    im2_add_diagnostics_test(iron_man_2_session_lifecycle_tests tests/session_lifecycle_tests.cpp)
    im2_add_diagnostics_test(iron_man_2_log_retention_tests tests/log_retention_tests.cpp)
    im2_add_diagnostics_test(iron_man_2_test_isolation_tests tests/test_isolation_tests.cpp)
    im2_add_diagnostics_test(iron_man_2_minidump_tests tests/minidump_tests.cpp)
    if(WIN32)
        im2_add_diagnostics_test(iron_man_2_minidump_real_tests tests/minidump_real_tests.cpp)
        target_link_libraries(iron_man_2_minidump_real_tests PRIVATE dbghelp)

        add_executable(iron_man_2_runtime_identity_tests tests/runtime_identity_tests.cpp)
        target_include_directories(iron_man_2_runtime_identity_tests PRIVATE tests)
        target_compile_definitions(iron_man_2_runtime_identity_tests PRIVATE
            "IM2_SDK_BIN_DIR=\"$<TARGET_FILE_DIR:rex::runtime>\""
            "IM2_RUNTIME_DLL=\"$<TARGET_FILE_NAME:rex::runtime>\"")
        target_link_libraries(iron_man_2_runtime_identity_tests PRIVATE iron_man_2_common_core rex::runtime)
        add_test(NAME iron_man_2_runtime_identity_tests COMMAND iron_man_2_runtime_identity_tests)
        set_tests_properties(iron_man_2_runtime_identity_tests PROPERTIES
            LABELS "offline-save;runtime-memory;gpu-stability;audio-xma;crash-diagnostics;cpu-runtime;gpu-performance" TIMEOUT 60)
    endif()

    # One aggregate per tools/test.ps1 group, so the script never lists test executables itself.
    function(im2_add_test_group name)
        add_custom_target(${name})
        add_dependencies(${name} ${ARGN})
        if(TARGET iron_man_2_runtime_identity_tests AND NOT name MATCHES "installer|icons")
            add_dependencies(${name} iron_man_2_runtime_identity_tests)
        endif()
    endfunction()
    get_property(_diagnostics_tests DIRECTORY PROPERTY IM2_DIAGNOSTICS_TESTS)
    im2_add_test_group(iron_man_2_installer_group iron_man_2_installer_tests)
    im2_add_test_group(iron_man_2_icons_group iron_man_2_icon_tests iron_man_2_gate_tests)
    im2_add_test_group(iron_man_2_offline_save_group iron_man_2_offline_save_tests)
    im2_add_test_group(iron_man_2_runtime_memory_group iron_man_2_physical_heap_stress)
    im2_add_test_group(iron_man_2_gpu_stability_group iron_man_2_gpu_stability_tests)
    im2_add_test_group(iron_man_2_audio_xma_group iron_man_2_audio_xma_tests)
    im2_add_test_group(iron_man_2_crash_diagnostics_group ${_diagnostics_tests})
    im2_add_test_group(iron_man_2_cpu_runtime_group iron_man_2_cpu_runtime_tests iron_man_2_ppc_instruction_tests)
    im2_add_test_group(iron_man_2_gpu_performance_group iron_man_2_gpu_performance_tests)
endif()
