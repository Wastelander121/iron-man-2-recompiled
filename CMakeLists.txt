cmake_minimum_required(VERSION 3.25)
project(iron_man_2 VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(cmake/Sdk.cmake)

# Clang does not protect the stack by default; MSVC-style command lines already do.
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(IM2_STACK_PROTECTOR "$<$<COMPILE_LANGUAGE:C,CXX>:-fstack-protector-strong>")
    add_compile_options("${IM2_STACK_PROTECTOR}")
endif()

find_package(Threads REQUIRED)
add_library(iron_man_2_installer STATIC
    src/build_diagnostics.cpp
    src/build_locators.cpp
    src/content_fs.cpp
    src/game_files.cpp
    src/install_source.cpp
    src/stfs.cpp
    src/xdvdfs.cpp
    src/xex_info.cpp
    tools/xex-dump/rijndael-alg-fst.c)
target_include_directories(iron_man_2_installer PUBLIC src PRIVATE tools/xex-dump)
# Public-domain reference AES, kept byte-identical to its upstream; its warnings are not ours.
set_source_files_properties(tools/xex-dump/rijndael-alg-fst.c TARGET_DIRECTORY iron_man_2_installer
    PROPERTIES COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")
target_link_libraries(iron_man_2_installer PRIVATE Threads::Threads)

# The SDK's own LZX decoder (libmspack's lzxd behind rex::filesystem::detail::LZXDecompress), compiled from the pinned
# SDK sources because rexfilesystem does not export it.
add_library(iron_man_2_lzx STATIC
    src/lzx_decoder.cpp
    "${IM2_SDK_SOURCE_DIR}/src/filesystem/lzx.cpp"
    "${IM2_SDK_SOURCE_DIR}/thirdparty/libmspack/libmspack/mspack/lzxd.c")
target_include_directories(iron_man_2_lzx PUBLIC src PRIVATE "${IM2_SDK_SOURCE_DIR}/src" "${IM2_SDK_DIR}/include"
    "${IM2_SDK_SOURCE_DIR}/thirdparty/libmspack/libmspack/mspack")
set_source_files_properties("${IM2_SDK_SOURCE_DIR}/thirdparty/libmspack/libmspack/mspack/lzxd.c"
    TARGET_DIRECTORY iron_man_2_lzx PROPERTIES COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")

# Session, crash and diagnostics code shared by the launcher and its headless tests.
add_library(iron_man_2_common_core STATIC
    src/app_settings.cpp
    src/setting_access.cpp
    src/crash_report.cpp
    src/cpu_requirements.cpp
    src/crash_dump.cpp
    src/diagnostics.cpp
    src/hang_report.cpp
    src/lifecycle.cpp
    src/log_path.cpp
    src/log_retention.cpp
    src/log_scrubber.cpp
    src/online/identity.cpp
    src/online/random.cpp
    src/runtime_package.cpp
    src/system_info.cpp
    src/updater/sha256.cpp
    src/updater/update_paths.cpp
    src/vulkan_layer_policy.cpp)
target_include_directories(iron_man_2_common_core PUBLIC src)
target_link_libraries(iron_man_2_common_core PUBLIC im2::sdk PRIVATE Threads::Threads)
string(JOIN "," _im2_release_dlls ${IM2_RELEASE_RUNTIME_DLLS})
target_compile_definitions(iron_man_2_common_core PRIVATE "IM2_BUILD_CONFIG=\"$<CONFIG>\""
    "IM2_RELEASE_RUNTIME_DLLS=\"${_im2_release_dlls}\"")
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
target_link_libraries(iron_man_2_common_logging PUBLIC iron_man_2_common_core im2::sdk
    PRIVATE Threads::Threads)
if(WIN32)
    target_link_libraries(iron_man_2_common_logging PRIVATE dbghelp)
endif()

# The frame-rate hook overrides a generated weak alias; the game and its fixture pull it from this archive alike.
add_library(iron_man_2_frame_rate STATIC src/frame_rate.cpp)
target_include_directories(iron_man_2_frame_rate PUBLIC src)
target_link_libraries(iron_man_2_frame_rate PUBLIC iron_man_2_common_core im2::sdk)

add_library(iron_man_2_skip_intro STATIC src/skip_intro.cpp)
target_include_directories(iron_man_2_skip_intro PUBLIC src)
target_link_libraries(iron_man_2_skip_intro PUBLIC iron_man_2_common_core im2::sdk)

add_library(iron_man_2_ultrawide_diagnostics STATIC src/ultrawide_diagnostics.cpp)
target_include_directories(iron_man_2_ultrawide_diagnostics PUBLIC src)
target_link_libraries(iron_man_2_ultrawide_diagnostics PUBLIC iron_man_2_common_core im2::sdk)

add_library(iron_man_2_gameplay_qol STATIC src/gameplay_qol.cpp src/subtitles.cpp)
target_include_directories(iron_man_2_gameplay_qol PUBLIC src)
target_link_libraries(iron_man_2_gameplay_qol PUBLIC iron_man_2_common_logging iron_man_2_common_core im2::sdk)
if(MSVC)
    target_compile_options(iron_man_2_gameplay_qol PRIVATE /utf-8)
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

if(WIN32)
    # Resource 1 is the executable's first icon, which Explorer and SDL's window class use. Its own library keeps the
    # host's quoted compile definitions away from the resource compiler.
    enable_language(RC)
    add_library(iron_man_2_app_icon OBJECT EXCLUDE_FROM_ALL packaging/windows/iron_man_2.rc)
    set_source_files_properties(packaging/windows/iron_man_2.rc PROPERTIES
        OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/packaging/icons/app-icon.ico")
endif()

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

    # Format, build and content diagnostics, locators and the import gate, on synthetic media in temporary
    # directories; the updater's lock is linked to prove both exclude each other.
    add_executable(iron_man_2_install_build_diagnostics_tests tests/install_build_diagnostics_tests.cpp
        src/updater/update_journal.cpp src/updater/sha256.cpp src/updater/update_paths.cpp)
    target_include_directories(iron_man_2_install_build_diagnostics_tests PRIVATE src tests tools/xex-dump)
    target_compile_definitions(iron_man_2_install_build_diagnostics_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_install_build_diagnostics_tests PRIVATE iron_man_2_installer iron_man_2_lzx Threads::Threads)
    if(MSVC)
        target_compile_options(iron_man_2_install_build_diagnostics_tests PRIVATE /utf-8)
    endif()
    add_test(NAME iron_man_2_install_build_diagnostics_tests COMMAND iron_man_2_install_build_diagnostics_tests)
    set_tests_properties(iron_man_2_install_build_diagnostics_tests PROPERTIES
        LABELS "install-build-diagnostics" TIMEOUT 120)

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
    target_compile_definitions(iron_man_2_icon_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    if(WIN32)
        target_link_libraries(iron_man_2_icon_tests PRIVATE iron_man_2_app_icon)
    endif()
    add_test(NAME iron_man_2_icon_tests COMMAND iron_man_2_icon_tests)
    set_tests_properties(iron_man_2_icon_tests PROPERTIES LABELS "launcher;icons" TIMEOUT 60)

    add_executable(iron_man_2_gate_tests tests/launcher_gate_tests.cpp)
    target_link_libraries(iron_man_2_gate_tests PRIVATE iron_man_2_installer)
    add_test(NAME iron_man_2_gate_tests COMMAND iron_man_2_gate_tests)
    set_tests_properties(iron_man_2_gate_tests PROPERTIES LABELS "launcher;gate" TIMEOUT 60)

    add_executable(iron_man_2_offline_save_tests tests/offline_save_tests.cpp "${IM2_SDK_SOURCE_DIR}/src/xam/achievement_manager.cpp")
    target_include_directories(iron_man_2_offline_save_tests PRIVATE src tests "${IM2_SDK_SOURCE_DIR}/src" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_offline_save_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_offline_save_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_offline_save_tests COMMAND iron_man_2_offline_save_tests)
    set_tests_properties(iron_man_2_offline_save_tests PROPERTIES LABELS "offline-save;profile;achievement" TIMEOUT 60)

    # Saves, profiles, achievements and user data on the v0.13 SDK: the XDBF reader and the achievement store compile in.
    add_executable(iron_man_2_saves_profiles_achievements_tests tests/saves_profiles_achievements_tests.cpp
        tests/save_persistence_tests.cpp src/user_data.cpp "${IM2_SDK_SOURCE_DIR}/src/filesystem/xdbf.cpp"
        "${IM2_SDK_SOURCE_DIR}/src/xam/achievement_manager.cpp" "${IM2_SDK_SOURCE_DIR}/src/codegen/tool_runtime.cpp")
    target_include_directories(iron_man_2_saves_profiles_achievements_tests PRIVATE src tests
        "${IM2_SDK_SOURCE_DIR}/src" "${IM2_SDK_SOURCE_DIR}/src/codegen" "${IM2_SDK_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_saves_profiles_achievements_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_XEX_FILE=\"${PROJECT_SOURCE_DIR}/game/xex/default.xex\"")
    if(MSVC)
        target_compile_options(iron_man_2_saves_profiles_achievements_tests PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_saves_profiles_achievements_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_saves_profiles_achievements_tests COMMAND iron_man_2_saves_profiles_achievements_tests)
    set_tests_properties(iron_man_2_saves_profiles_achievements_tests PROPERTIES
        LABELS "saves-profiles-achievements;offline-save" TIMEOUT 240)

    add_executable(iron_man_2_physical_heap_stress tests/physical_heap_stress.cpp)
    target_include_directories(iron_man_2_physical_heap_stress PRIVATE "${IM2_SDK_DIR}/include")
    if(MSVC)
        target_compile_options(iron_man_2_physical_heap_stress PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_physical_heap_stress PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_physical_heap_stress COMMAND iron_man_2_physical_heap_stress)
    set_tests_properties(iron_man_2_physical_heap_stress PROPERTIES LABELS "physical-heap;runtime-memory" TIMEOUT 120)

    add_executable(iron_man_2_gpu_stability_tests tests/gpu_stability_tests.cpp)
    target_include_directories(iron_man_2_gpu_stability_tests PRIVATE "${IM2_SDK_SOURCE_DIR}/src")
    target_compile_definitions(iron_man_2_gpu_stability_tests PRIVATE
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\"" "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_gpu_stability_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_gpu_stability_tests COMMAND iron_man_2_gpu_stability_tests)
    set_tests_properties(iron_man_2_gpu_stability_tests PROPERTIES LABELS "gpu-stability" TIMEOUT 120)

    add_executable(iron_man_2_gpu_performance_tests tests/gpu_performance_tests.cpp
        src/app_settings.cpp src/setting_access.cpp)
    target_include_directories(iron_man_2_gpu_performance_tests PRIVATE src tests "${IM2_SDK_SOURCE_DIR}/include"
        "${IM2_SDK_DIR}/include"
        "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${IM2_SDK_SOURCE_DIR}/thirdparty/spdlog/include")
    target_compile_definitions(iron_man_2_gpu_performance_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
        "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::app>\"")
    target_link_libraries(iron_man_2_gpu_performance_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_gpu_performance_tests COMMAND iron_man_2_gpu_performance_tests)
    set_tests_properties(iron_man_2_gpu_performance_tests PROPERTIES LABELS "gpu-performance" TIMEOUT 180)

    add_executable(iron_man_2_gpu_presentation_tests tests/gpu_presentation_tests.cpp)
    target_include_directories(iron_man_2_gpu_presentation_tests PRIVATE src "${IM2_SDK_SOURCE_DIR}/src"
        "${IM2_SDK_SOURCE_DIR}/include" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_gpu_presentation_tests PRIVATE
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_gpu_presentation_tests PRIVATE im2::sdk Threads::Threads)
    if(WIN32)
        target_link_libraries(iron_man_2_gpu_presentation_tests PRIVATE d3d12 dxgi)
    endif()
    add_test(NAME iron_man_2_gpu_presentation_tests COMMAND iron_man_2_gpu_presentation_tests)
    set_tests_properties(iron_man_2_gpu_presentation_tests PROPERTIES LABELS "gpu-performance" TIMEOUT 120)

    # The Linux pipeline cache helper is compiled from the patch that ships it, as the Linux GPU plugin builds it.
    set(_vkpc_dir "${CMAKE_CURRENT_BINARY_DIR}/linux-vulkan-parity/include")
    set(_vkpc_header "${_vkpc_dir}/gpu/xenos/vulkan/pipeline_cache_blob.h")
    set(_vkpc_patch "${IM2_PATCH_DIR}/0196-vulkan-pipeline-cache-validated-persistence.linux.patch")
    add_custom_command(OUTPUT "${_vkpc_header}"
        COMMAND "${CMAKE_COMMAND}" "-DPATCH=${_vkpc_patch}" "-DFILE=src/gpu/xenos/vulkan/pipeline_cache_blob.h"
            "-DOUTPUT=${_vkpc_header}" -P "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        DEPENDS "${_vkpc_patch}" "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        VERBATIM)
    add_executable(iron_man_2_linux_vulkan_parity_tests tests/linux_vulkan_parity_tests.cpp src/vulkan_layer_policy.cpp
        "${_vkpc_header}")
    target_include_directories(iron_man_2_linux_vulkan_parity_tests PRIVATE src tests "${_vkpc_dir}"
        "${IM2_SDK_SOURCE_DIR}/include" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_linux_vulkan_parity_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\"")
    target_link_libraries(iron_man_2_linux_vulkan_parity_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_linux_vulkan_parity_tests COMMAND iron_man_2_linux_vulkan_parity_tests)
    set_tests_properties(iron_man_2_linux_vulkan_parity_tests PROPERTIES LABELS "linux-vulkan-parity" TIMEOUT 180)

    add_executable(iron_man_2_advanced_graphics_tests tests/advanced_graphics_tests.cpp)
    target_include_directories(iron_man_2_advanced_graphics_tests PRIVATE src tests
        "${IM2_SDK_SOURCE_DIR}/include" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_advanced_graphics_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_advanced_graphics_tests PRIVATE iron_man_2_common_core im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_advanced_graphics_tests COMMAND iron_man_2_advanced_graphics_tests)
    set_tests_properties(iron_man_2_advanced_graphics_tests PROPERTIES LABELS "advanced-graphics" TIMEOUT 120)

    set(_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/guest-fixtures")
    set(_fixture_sources)
    foreach(_function sub_8241E0A0 sub_823B5318 sub_827D1380 __savegprlr_24 __restgprlr_24
            sub_822A1ED0 sub_822FA3E0 sub_827CD9F0 sub_8229FD78 sub_82416DD8 __savegprlr_29 __restgprlr_29)
        set(_fixture "${_fixture_dir}/${_function}.inc")
        add_custom_command(OUTPUT "${_fixture}"
            COMMAND "${CMAKE_COMMAND}" "-DGENERATED_DIR=${PROJECT_SOURCE_DIR}/generated/default"
                "-DFUNCTION=${_function}" "-DOUTPUT=${_fixture}" -P "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            DEPENDS "${PROJECT_SOURCE_DIR}/generated/codegen-inputs.stamp" "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            VERBATIM)
        list(APPEND _fixture_sources "${_fixture}")
    endforeach()
    add_executable(iron_man_2_guest_timing_fixture_tests tests/guest_timing_fixture_tests.cpp ${_fixture_sources})
    target_include_directories(iron_man_2_guest_timing_fixture_tests PRIVATE src tests "${_fixture_dir}"
        "${PROJECT_SOURCE_DIR}/generated/default" "${IM2_SDK_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_guest_timing_fixture_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_FIXTURE_DIR=\"${_fixture_dir}\"")
    target_link_libraries(iron_man_2_guest_timing_fixture_tests PRIVATE iron_man_2_frame_rate im2::sdk Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_guest_timing_fixture_tests)
    add_test(NAME iron_man_2_guest_timing_fixture_tests COMMAND iron_man_2_guest_timing_fixture_tests)
    set_tests_properties(iron_man_2_guest_timing_fixture_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

    set(_flight_fixture_sources)
    foreach(_function sub_823CE9F8 sub_82238270 sub_821A6DD8 __savegprlr_28 __restgprlr_28 __savefpr_24
            __restfpr_24 __savefpr_25 __restfpr_25)
        set(_fixture "${_fixture_dir}/flight/${_function}.inc")
        add_custom_command(OUTPUT "${_fixture}"
            COMMAND "${CMAKE_COMMAND}" "-DGENERATED_DIR=${PROJECT_SOURCE_DIR}/generated/default"
                "-DFUNCTION=${_function}" "-DOUTPUT=${_fixture}" -P "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            DEPENDS "${PROJECT_SOURCE_DIR}/generated/codegen-inputs.stamp" "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            VERBATIM)
        list(APPEND _flight_fixture_sources "${_fixture}")
    endforeach()
    add_executable(iron_man_2_flight_fixture_tests tests/flight_fixture_tests.cpp ${_flight_fixture_sources})
    target_include_directories(iron_man_2_flight_fixture_tests PRIVATE src tests "${_fixture_dir}/flight"
        "${PROJECT_SOURCE_DIR}/generated/default" "${IM2_SDK_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_flight_fixture_tests PRIVATE
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\"")
    target_link_libraries(iron_man_2_flight_fixture_tests PRIVATE iron_man_2_common_core im2::sdk Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_flight_fixture_tests)
    add_test(NAME iron_man_2_flight_fixture_tests COMMAND iron_man_2_flight_fixture_tests)
    set_tests_properties(iron_man_2_flight_fixture_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

    set(_skip_fixture_sources)
    foreach(_function sub_82306688 sub_82305518 sub_82314350 __savegprlr_18 __restgprlr_18 __savegprlr_29
            __restgprlr_29)
        set(_fixture "${_fixture_dir}/skip-intro/${_function}.inc")
        add_custom_command(OUTPUT "${_fixture}"
            COMMAND "${CMAKE_COMMAND}" "-DGENERATED_DIR=${PROJECT_SOURCE_DIR}/generated/default"
                "-DFUNCTION=${_function}" "-DOUTPUT=${_fixture}" -P "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            DEPENDS "${PROJECT_SOURCE_DIR}/generated/codegen-inputs.stamp" "${PROJECT_SOURCE_DIR}/tests/extract_guest_function.cmake"
            VERBATIM)
        list(APPEND _skip_fixture_sources "${_fixture}")
    endforeach()
    add_executable(iron_man_2_skip_intro_fixture_tests tests/skip_intro_fixture_tests.cpp ${_skip_fixture_sources})
    target_include_directories(iron_man_2_skip_intro_fixture_tests PRIVATE src tests "${_fixture_dir}/skip-intro"
        "${PROJECT_SOURCE_DIR}/generated/default" "${IM2_SDK_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_skip_intro_fixture_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_FIXTURE_DIR=\"${_fixture_dir}/skip-intro\"")
    target_link_libraries(iron_man_2_skip_intro_fixture_tests PRIVATE iron_man_2_skip_intro im2::sdk Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_skip_intro_fixture_tests)
    add_test(NAME iron_man_2_skip_intro_fixture_tests COMMAND iron_man_2_skip_intro_fixture_tests)
    set_tests_properties(iron_man_2_skip_intro_fixture_tests PROPERTIES LABELS "launcher-parity" TIMEOUT 120)

    add_executable(iron_man_2_render_scale_tests tests/render_scale_tests.cpp)
    target_include_directories(iron_man_2_render_scale_tests PRIVATE src)
    add_test(NAME iron_man_2_render_scale_tests COMMAND iron_man_2_render_scale_tests)
    set_tests_properties(iron_man_2_render_scale_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

    add_executable(iron_man_2_audio_xma_tests tests/audio_xma_tests.cpp "${IM2_SDK_SOURCE_DIR}/src/apu/mix.cpp")
    target_include_directories(iron_man_2_audio_xma_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include"
        "${IM2_SDK_SOURCE_DIR}/include" "${IM2_SDK_SOURCE_DIR}/src")
    target_compile_definitions(iron_man_2_audio_xma_tests PRIVATE
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_compile_options(iron_man_2_audio_xma_tests PRIVATE -mssse3)
    target_link_libraries(iron_man_2_audio_xma_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_audio_xma_tests COMMAND iron_man_2_audio_xma_tests)
    set_tests_properties(iron_man_2_audio_xma_tests PROPERTIES LABELS "audio-xma" TIMEOUT 120)

    add_executable(iron_man_2_cpu_runtime_tests tests/cpu_runtime_tests.cpp tests/cpu_runtime_guest_lock.cpp)
    target_include_directories(iron_man_2_cpu_runtime_tests PRIVATE tests "${PROJECT_SOURCE_DIR}/generated/default"
        "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${IM2_SDK_SOURCE_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/src")
    target_compile_definitions(iron_man_2_cpu_runtime_tests PRIVATE
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_cpu_runtime_tests PRIVATE im2::sdk Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_cpu_runtime_tests)
    add_test(NAME iron_man_2_cpu_runtime_tests COMMAND iron_man_2_cpu_runtime_tests)
    set_tests_properties(iron_man_2_cpu_runtime_tests PROPERTIES LABELS "cpu-runtime" TIMEOUT 180)

    # Title shutdown ordering on a real tool-mode runtime: a guest thread blocked on GPU progress stops once the
    # graphics interrupt handler runs during termination.
    add_executable(iron_man_2_title_shutdown_tests tests/title_shutdown_tests.cpp
        "${IM2_SDK_SOURCE_DIR}/src/codegen/tool_runtime.cpp")
    target_include_directories(iron_man_2_title_shutdown_tests PRIVATE tests
        "${IM2_SDK_SOURCE_DIR}/src" "${IM2_SDK_SOURCE_DIR}/src/codegen" "${IM2_SDK_DIR}/include"
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_title_shutdown_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\"" "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_title_shutdown_tests PRIVATE im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_title_shutdown_tests COMMAND iron_man_2_title_shutdown_tests)
    set_tests_properties(iron_man_2_title_shutdown_tests PROPERTIES LABELS "cpu-runtime" TIMEOUT 120)

    # keybinds.h needs the TRG settings interface only, found where tools/build.ps1 looks for the launcher.
    set(_trg_test_candidates)
    if(IM2_TRG_LAUNCHER_DIR)
        list(APPEND _trg_test_candidates "${IM2_TRG_LAUNCHER_DIR}/include")
    endif()
    find_path(IM2_TRG_TEST_INCLUDE trg/settings.h NO_DEFAULT_PATH PATHS ${_trg_test_candidates}
        "${PROJECT_SOURCE_DIR}/third_party/trg-launcher/include"
        "${PROJECT_SOURCE_DIR}/../tmnt-turtles-in-time-reshelled-recompiled/third_party/trg-launcher/include")
    if(IM2_TRG_TEST_INCLUDE)
        add_executable(iron_man_2_input_controller_tests tests/input_controller_tests.cpp src/controller_db.cpp
            src/imgui_gamepad.cpp src/runtime_sdl.cpp src/sdl_pads.cpp
            src/app_settings.cpp src/setting_access.cpp)
        target_include_directories(iron_man_2_input_controller_tests PRIVATE src tests
            "${IM2_SDK_SOURCE_DIR}/include" "${IM2_SDK_DIR}/include" "${IM2_TRG_TEST_INCLUDE}")
        target_compile_definitions(iron_man_2_input_controller_tests PRIVATE
            "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
            "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
            "IM2_SDK_INCLUDE_DIR=\"${IM2_SDK_DIR}/include\""
            "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::app>\"")
        target_link_libraries(iron_man_2_input_controller_tests PRIVATE im2::sdk Threads::Threads)
        add_test(NAME iron_man_2_input_controller_tests COMMAND iron_man_2_input_controller_tests)
        set_tests_properties(iron_man_2_input_controller_tests PROPERTIES LABELS "input-controller" TIMEOUT 120)
    else()
        message(WARNING "TRG Launcher headers not found: the InputController tests are not built")
        add_custom_target(iron_man_2_input_controller_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
    endif()

    if(IM2_TRG_TEST_INCLUDE)
        add_executable(iron_man_2_display_timing_tests tests/display_timing_tests.cpp
            src/app_settings.cpp src/setting_access.cpp)
        target_include_directories(iron_man_2_display_timing_tests PRIVATE src tests "${IM2_SDK_SOURCE_DIR}/include"
            "${IM2_SDK_SOURCE_DIR}/src" "${IM2_SDK_DIR}/include" "${IM2_TRG_TEST_INCLUDE}")
        target_compile_definitions(iron_man_2_display_timing_tests PRIVATE
            "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
            "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
        target_link_libraries(iron_man_2_display_timing_tests PRIVATE im2::sdk Threads::Threads)
        add_test(NAME iron_man_2_display_timing_tests COMMAND iron_man_2_display_timing_tests)
        set_tests_properties(iron_man_2_display_timing_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)
    else()
        add_custom_target(iron_man_2_display_timing_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
    endif()

    # The launcher's pages, drawn headless: needs the whole launcher library, so the TRG Launcher checkout too.
    if(IM2_TRG_TEST_INCLUDE)
        if(NOT TARGET iron_man_2_launcher)
            get_filename_component(IM2_TRG_LAUNCHER_DIR "${IM2_TRG_TEST_INCLUDE}" DIRECTORY)
            include(cmake/Launcher.cmake)
        endif()
        target_compile_definitions(iron_man_2_launcher PRIVATE IM2_TEST_BUILD=1)
        add_executable(iron_man_2_launcher_parity_tests tests/launcher_parity_tests.cpp)
        target_include_directories(iron_man_2_launcher_parity_tests PRIVATE tests "${IM2_SDK_DIR}/include" "${IM2_SDK_SOURCE_DIR}/src")
        target_compile_definitions(iron_man_2_launcher_parity_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
            "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::app>\"")
        target_link_libraries(iron_man_2_launcher_parity_tests PRIVATE iron_man_2_launcher Threads::Threads)
        if(MSVC)
            target_compile_options(iron_man_2_launcher_parity_tests PRIVATE /utf-8)
        endif()
        if(WIN32)
            target_link_libraries(iron_man_2_launcher_parity_tests PRIVATE dxgi d3d12)
        else()
            add_library(iron_man_2_fake_vulkan SHARED tests/fake_vulkan_driver.cpp)
            target_include_directories(iron_man_2_fake_vulkan SYSTEM PRIVATE "${IM2_SDK_DIR}/include")
            set_target_properties(iron_man_2_fake_vulkan PROPERTIES EXCLUDE_FROM_ALL ON)
            add_dependencies(iron_man_2_launcher_parity_tests iron_man_2_fake_vulkan)
            target_compile_definitions(iron_man_2_launcher_parity_tests PRIVATE
                "IM2_FAKE_VULKAN_LIBRARY=\"$<TARGET_FILE:iron_man_2_fake_vulkan>\"")
        endif()
        add_test(NAME iron_man_2_launcher_parity_tests COMMAND iron_man_2_launcher_parity_tests)
        set_tests_properties(iron_man_2_launcher_parity_tests PROPERTIES LABELS "launcher-parity" TIMEOUT 300)
    else()
        add_custom_target(iron_man_2_launcher_parity_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
    endif()

    # Portuguese (Brazil): the one Language setting and its migration, the embedded game text and achievement tables,
    # and the translated string table package, on synthetic packages in isolated folders.
    if(IM2_TRG_TEST_INCLUDE)
        add_executable(iron_man_2_localization_tests tests/localization_tests.cpp)
        target_include_directories(iron_man_2_localization_tests PRIVATE src tests)
        target_compile_definitions(iron_man_2_localization_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
        target_link_libraries(iron_man_2_localization_tests PRIVATE iron_man_2_launcher Threads::Threads)
        add_test(NAME iron_man_2_localization_tests COMMAND iron_man_2_localization_tests)
        set_tests_properties(iron_man_2_localization_tests PROPERTIES LABELS "localization" TIMEOUT 60)
    else()
        add_custom_target(iron_man_2_localization_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
    endif()

    # Gameplay quality of life: the Subtitles setting and its guest preference, the six-language Exit Game overlay and
    # the host exit channel, on the real core package and image when the repository has them.
    add_executable(iron_man_2_gameplay_qol_tests tests/gameplay_qol_tests.cpp
        src/updater/third_party/miniz/miniz.c src/settings_file.cpp)
    target_include_directories(iron_man_2_gameplay_qol_tests PRIVATE src tests)
    target_compile_definitions(iron_man_2_gameplay_qol_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_gameplay_qol_tests PRIVATE iron_man_2_gameplay_qol iron_man_2_common_logging
        iron_man_2_common_core im2::sdk Threads::Threads)
    if(MSVC)
        target_compile_options(iron_man_2_gameplay_qol_tests PRIVATE /utf-8)
    endif()
    add_test(NAME iron_man_2_gameplay_qol_tests COMMAND iron_man_2_gameplay_qol_tests)
    set_tests_properties(iron_man_2_gameplay_qol_tests PROPERTIES LABELS "gameplay-qol" TIMEOUT 120)

    # The Bug Report client: package, privacy filter, crash dumps, My reports, task ownership, and the exchange with the
    # report service. The service tests talk to the Worker's own protocol code on the loopback interface (tools/test.ps1).
    if(IM2_TRG_TEST_INCLUDE)
        add_executable(iron_man_2_bug_report_feedback_tests tests/bug_report_feedback_tests.cpp)
        target_include_directories(iron_man_2_bug_report_feedback_tests PRIVATE src tests)
        target_compile_definitions(iron_man_2_bug_report_feedback_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
        target_link_libraries(iron_man_2_bug_report_feedback_tests PRIVATE iron_man_2_launcher Threads::Threads)
        if(MSVC)
            target_compile_options(iron_man_2_bug_report_feedback_tests PRIVATE /utf-8)
        endif()
        if(WIN32)
            target_link_libraries(iron_man_2_bug_report_feedback_tests PRIVATE ws2_32 dxgi d3d12)
        endif()
        add_test(NAME iron_man_2_bug_report_feedback_tests COMMAND iron_man_2_bug_report_feedback_tests)
        set_tests_properties(iron_man_2_bug_report_feedback_tests PROPERTIES LABELS "bug-report-feedback" TIMEOUT 180)
        set(_bug_report_feedback_tests iron_man_2_bug_report_feedback_tests)
    else()
        add_custom_target(iron_man_2_bug_report_feedback_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
        set(_bug_report_feedback_tests iron_man_2_bug_report_feedback_tests)
    endif()

    # UI pacing, first-present show, graphics failure reporting, placement, F11 and lifecycle; headless.
    add_executable(iron_man_2_launcher_robustness_tests tests/launcher_robustness_tests.cpp)
    target_include_directories(iron_man_2_launcher_robustness_tests PRIVATE src tests
        "${IM2_SDK_SOURCE_DIR}/include")
    target_compile_definitions(iron_man_2_launcher_robustness_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_launcher_robustness_tests PRIVATE iron_man_2_common_logging
        iron_man_2_common_core Threads::Threads)
    # The graphics card reset edits a real settings file through the launcher's own code.
    if(TARGET iron_man_2_launcher)
        target_link_libraries(iron_man_2_launcher_robustness_tests PRIVATE iron_man_2_launcher)
        target_compile_definitions(iron_man_2_launcher_robustness_tests PRIVATE IM2_ROBUSTNESS_LAUNCHER=1)
        if(WIN32)
            target_link_libraries(iron_man_2_launcher_robustness_tests PRIVATE dxgi d3d12)
        endif()
    endif()
    if(MSVC)
        target_compile_options(iron_man_2_launcher_robustness_tests PRIVATE /utf-8)
    endif()
    add_test(NAME iron_man_2_launcher_robustness_tests COMMAND iron_man_2_launcher_robustness_tests)
    set_tests_properties(iron_man_2_launcher_robustness_tests PROPERTIES LABELS "launcher-robustness" TIMEOUT 120)

    # Updater: releases, checksums, ZIP safety, install transaction and recovery, in temporary directories only.
    # The transaction is built as the helper builds it.
    set(_updater_hardening_tests iron_man_2_updater_hardening_tests)
    add_executable(iron_man_2_updater_hardening_tests tests/updater_hardening_tests.cpp
        src/updater/github_release.cpp src/updater/json.cpp src/updater/version.cpp src/updater/update_zip.cpp
        src/updater/third_party/miniz/miniz.c src/updater/update_job.cpp src/updater/update_journal.cpp
        src/updater/install_transaction.cpp src/updater/update_platform.cpp)
    target_include_directories(iron_man_2_updater_hardening_tests PRIVATE src tests)
    target_compile_definitions(iron_man_2_updater_hardening_tests PRIVATE IM2_UPDATER_HELPER_BUILD=1
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_updater_hardening_tests PRIVATE iron_man_2_common_core Threads::Threads)
    if(WIN32)
        target_link_libraries(iron_man_2_updater_hardening_tests PRIVATE shell32)
        set_source_files_properties(src/updater/third_party/miniz/miniz.c TARGET_DIRECTORY
            iron_man_2_updater_hardening_tests PROPERTIES
            COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/UWIN32_LEAN_AND_MEAN,-UWIN32_LEAN_AND_MEAN>")
    endif()
    if(MSVC)
        target_compile_options(iron_man_2_updater_hardening_tests PRIVATE /utf-8)
    endif()
    add_test(NAME iron_man_2_updater_hardening_tests COMMAND iron_man_2_updater_hardening_tests)
    set_tests_properties(iron_man_2_updater_hardening_tests PROPERTIES LABELS "updater-hardening" TIMEOUT 120)

    # The controller against a loopback HTTP server on a free port; nothing reaches the network.
    if(TARGET iron_man_2_launcher)
        add_executable(iron_man_2_updater_network_tests tests/updater_network_tests.cpp)
        target_include_directories(iron_man_2_updater_network_tests PRIVATE src tests)
        target_compile_definitions(iron_man_2_updater_network_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_PORT_VERSION_TEXT=\"${PROJECT_VERSION}\"")
        target_link_libraries(iron_man_2_updater_network_tests PRIVATE iron_man_2_launcher Threads::Threads)
        if(WIN32)
            target_link_libraries(iron_man_2_updater_network_tests PRIVATE ws2_32 dxgi d3d12)
        endif()
        if(MSVC)
            target_compile_options(iron_man_2_updater_network_tests PRIVATE /utf-8)
        endif()
        add_test(NAME iron_man_2_updater_network_tests COMMAND iron_man_2_updater_network_tests)
        set_tests_properties(iron_man_2_updater_network_tests PROPERTIES LABELS "updater-hardening" TIMEOUT 180)
        list(APPEND _updater_hardening_tests iron_man_2_updater_network_tests)

        # The same update_config.cpp as Release compiles it and as development builds do.
        foreach(_mode IN ITEMS release development)
            set(_name iron_man_2_update_config_${_mode}_tests)
            add_executable(${_name} tests/update_config_override_tests.cpp src/update_config.cpp)
            target_include_directories(${_name} PRIVATE src tests)
            target_link_libraries(${_name} PRIVATE iron_man_2_launcher Threads::Threads)
            if(_mode STREQUAL "development")
                target_compile_definitions(${_name} PRIVATE IM2_UPDATE_TEST_OVERRIDES)
            endif()
            if(WIN32)
                target_link_libraries(${_name} PRIVATE dxgi d3d12)
            endif()
            add_test(NAME ${_name} COMMAND ${_name})
            set_tests_properties(${_name} PROPERTIES LABELS "updater-hardening" TIMEOUT 30)
            list(APPEND _updater_hardening_tests ${_name})
        endforeach()
    endif()

    # The real trg-updater against a copied install; the restarted program only writes a marker file.
    if(TARGET trg-updater)
        add_executable(iron_man_2_update_restart_marker WIN32 EXCLUDE_FROM_ALL tests/update_restart_marker.cpp)
        target_link_libraries(iron_man_2_update_restart_marker PRIVATE shell32)
        add_executable(iron_man_2_updater_helper_tests tests/updater_helper_tests.cpp src/updater/update_job.cpp)
        target_include_directories(iron_man_2_updater_helper_tests PRIVATE src tests)
        target_link_libraries(iron_man_2_updater_helper_tests PRIVATE iron_man_2_common_core)
        if(MSVC)
            target_compile_options(iron_man_2_updater_helper_tests PRIVATE /utf-8)
        endif()
        target_compile_definitions(iron_man_2_updater_helper_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_UPDATER_EXE=\"$<TARGET_FILE:trg-updater>\""
            "IM2_MARKER_EXE=\"$<TARGET_FILE:iron_man_2_update_restart_marker>\"")
        add_dependencies(iron_man_2_updater_helper_tests trg-updater iron_man_2_update_restart_marker)
        add_test(NAME iron_man_2_updater_helper_tests COMMAND iron_man_2_updater_helper_tests)
        set_tests_properties(iron_man_2_updater_helper_tests PROPERTIES LABELS "updater-hardening" TIMEOUT 120)
        list(APPEND _updater_hardening_tests iron_man_2_updater_helper_tests)
    endif()

    # The SDK's input system and SDL3 driver against stand-ins for SDL and the UI thread. The baseline build uses the
    # driver without patch 0207 and passes only when it deadlocks.
    set(_input_hid "${IM2_SDK_SOURCE_DIR}/src/hid")
    set(_input_pump_patch "${IM2_PATCH_DIR}/0207-sdl-input-pump-does-not-wait-for-ui-thread.patch")
    set(_input_baseline "${CMAKE_CURRENT_BINARY_DIR}/input_deadlock/sdl3_input_driver_baseline.cpp")
    add_custom_command(OUTPUT "${_input_baseline}"
        COMMAND "${CMAKE_COMMAND}" "-DPATCH=${_input_pump_patch}" -DFILE=src/hid/sdl3/sdl3_input_driver.cpp
            "-DSOURCE=${_input_hid}/sdl3/sdl3_input_driver.cpp" "-DOUTPUT=${_input_baseline}"
            -P "${PROJECT_SOURCE_DIR}/tests/revert_patch_file.cmake"
        DEPENDS "${_input_pump_patch}" "${_input_hid}/sdl3/sdl3_input_driver.cpp"
            "${PROJECT_SOURCE_DIR}/tests/revert_patch_file.cmake"
        VERBATIM)
    foreach(_variant IN ITEMS deadlock deadlock_baseline)
        if(_variant STREQUAL "deadlock")
            set(_input_driver "${_input_hid}/sdl3/sdl3_input_driver.cpp")
        else()
            set(_input_driver "${_input_baseline}")
        endif()
        set(_input_test iron_man_2_input_${_variant}_tests)
        add_executable(${_input_test} tests/input_deadlock_tests.cpp "${_input_driver}"
            "${_input_hid}/assignment.cpp" "${_input_hid}/binding.cpp" "${_input_hid}/idle_pad.cpp"
            "${_input_hid}/input_system.cpp" "${_input_hid}/key_capture.cpp" "${_input_hid}/keyboard_mouse_pad.cpp"
            "${_input_hid}/keystroke.cpp" "${_input_hid}/merge.cpp")
        target_include_directories(${_input_test} PRIVATE "${IM2_SDK_DIR}/include" "${IM2_SDK_SOURCE_DIR}/src")
        target_compile_definitions(${_input_test} PRIVATE REX_BUILDING_HID)
        target_link_libraries(${_input_test} PRIVATE rex::sdk Threads::Threads)
        rexglue_apply_target_settings(${_input_test})
        rexglue_link_host_allocator(${_input_test})
        add_test(NAME ${_input_test} COMMAND ${_input_test})
        set_tests_properties(${_input_test} PROPERTIES LABELS "input-controller" TIMEOUT 60)
    endforeach()
    target_compile_definitions(iron_man_2_input_deadlock_baseline_tests PRIVATE IM2_EXPECT_DEADLOCK)

    # Real SDL virtual controllers. Linux only: SDL's Windows joystick driver always opens a device window.
    set(_input_sdl_device_tests)
    if(NOT WIN32)
        add_executable(iron_man_2_input_sdl_device_tests tests/input_sdl_device_tests.cpp src/controller_db.cpp
            src/imgui_gamepad.cpp src/runtime_sdl.cpp src/sdl_pads.cpp
            src/app_settings.cpp src/setting_access.cpp)
        target_include_directories(iron_man_2_input_sdl_device_tests PRIVATE src tests "${IM2_SDK_DIR}/include")
        target_compile_definitions(iron_man_2_input_sdl_device_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
        target_link_libraries(iron_man_2_input_sdl_device_tests PRIVATE im2::sdk Threads::Threads)
        add_test(NAME iron_man_2_input_sdl_device_tests COMMAND iron_man_2_input_sdl_device_tests)
        set_tests_properties(iron_man_2_input_sdl_device_tests PROPERTIES LABELS "input-controller" TIMEOUT 120)
        set(_input_sdl_device_tests iron_man_2_input_sdl_device_tests)
    endif()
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

    add_executable(iron_man_2_build_release_hardening_tests tests/build_release_hardening_tests.cpp)
    target_include_directories(iron_man_2_build_release_hardening_tests PRIVATE src tests)
    if(MSVC)
        target_compile_options(iron_man_2_build_release_hardening_tests PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_build_release_hardening_tests PRIVATE iron_man_2_common_core Threads::Threads)
    add_test(NAME iron_man_2_build_release_hardening_tests COMMAND iron_man_2_build_release_hardening_tests)
    set_tests_properties(iron_man_2_build_release_hardening_tests PROPERTIES LABELS "build-test-release-hardening" TIMEOUT 60)

    # The shader storage helper is compiled from the patch that ships it, as both GPU plugins build it.
    set(_ssv_dir "${CMAKE_CURRENT_BINARY_DIR}/shader-storage/include")
    set(_ssv_header "${_ssv_dir}/gpu/xenos/shader_storage_validation.h")
    set(_ssv_patch "${IM2_PATCH_DIR}/0198-shader-storage-validation.patch")
    add_custom_command(OUTPUT "${_ssv_header}"
        COMMAND "${CMAKE_COMMAND}" "-DPATCH=${_ssv_patch}" "-DFILE=src/gpu/xenos/shader_storage_validation.h"
            "-DOUTPUT=${_ssv_header}" -P "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        DEPENDS "${_ssv_patch}" "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        VERBATIM)
    add_executable(iron_man_2_shader_storage_tests tests/shader_storage_tests.cpp "${_ssv_header}")
    target_include_directories(iron_man_2_shader_storage_tests PRIVATE tests "${_ssv_dir}" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_shader_storage_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${IM2_PATCH_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${IM2_SDK_SOURCE_DIR}\""
        "IM2_SHADER_STORAGE_HEADER=\"${_ssv_header}\"")
    if(MSVC)
        target_compile_options(iron_man_2_shader_storage_tests PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_shader_storage_tests PRIVATE Threads::Threads)
    add_test(NAME iron_man_2_shader_storage_tests COMMAND iron_man_2_shader_storage_tests)
    set_tests_properties(iron_man_2_shader_storage_tests PROPERTIES
        LABELS "build-test-release-hardening;gpu-stability;linux-vulkan-parity" TIMEOUT 60)

    if(WIN32)
        im2_add_diagnostics_test(iron_man_2_minidump_real_tests tests/minidump_real_tests.cpp)
        target_link_libraries(iron_man_2_minidump_real_tests PRIVATE dbghelp)

        add_executable(iron_man_2_runtime_identity_tests tests/runtime_identity_tests.cpp)
        target_include_directories(iron_man_2_runtime_identity_tests PRIVATE tests)
        target_compile_definitions(iron_man_2_runtime_identity_tests PRIVATE
            "IM2_SDK_BIN_DIR=\"$<TARGET_FILE_DIR:rex::app>\""
            "IM2_RUNTIME_DLL=\"$<TARGET_FILE_NAME:rex::app>\"")
        target_link_libraries(iron_man_2_runtime_identity_tests PRIVATE iron_man_2_common_core im2::sdk)
        add_test(NAME iron_man_2_runtime_identity_tests COMMAND iron_man_2_runtime_identity_tests)
        set_tests_properties(iron_man_2_runtime_identity_tests PROPERTIES
            LABELS "offline-save;runtime-memory;gpu-stability;audio-xma;crash-diagnostics;cpu-runtime;gpu-performance;linux-vulkan-parity;display-timing;input-controller;launcher-parity;launcher-robustness;saves-profiles-achievements;updater-hardening;bug-report-feedback;build-test-release-hardening;advanced-graphics;localization" TIMEOUT 60)
    endif()

    # One aggregate per tools/test.ps1 group, so the script never lists test executables itself.
    function(im2_add_test_group name)
        add_custom_target(${name})
        add_dependencies(${name} ${ARGN})
        if(TARGET iron_man_2_runtime_identity_tests AND NOT name MATCHES "installer|icons|install_build")
            add_dependencies(${name} iron_man_2_runtime_identity_tests)
        endif()
    endfunction()
    get_property(_diagnostics_tests DIRECTORY PROPERTY IM2_DIAGNOSTICS_TESTS)
    im2_add_test_group(iron_man_2_installer_group iron_man_2_installer_tests)
    im2_add_test_group(iron_man_2_install_build_diagnostics_group iron_man_2_install_build_diagnostics_tests)
    im2_add_test_group(iron_man_2_icons_group iron_man_2_icon_tests iron_man_2_gate_tests)
    im2_add_test_group(iron_man_2_offline_save_group iron_man_2_offline_save_tests
        iron_man_2_saves_profiles_achievements_tests)
    im2_add_test_group(iron_man_2_saves_profiles_achievements_group iron_man_2_saves_profiles_achievements_tests)
    im2_add_test_group(iron_man_2_runtime_memory_group iron_man_2_physical_heap_stress)
    im2_add_test_group(iron_man_2_gpu_stability_group iron_man_2_gpu_stability_tests iron_man_2_shader_storage_tests)
    im2_add_test_group(iron_man_2_audio_xma_group iron_man_2_audio_xma_tests)
    im2_add_test_group(iron_man_2_crash_diagnostics_group ${_diagnostics_tests})
    set(_cpu_runtime_tests iron_man_2_cpu_runtime_tests iron_man_2_title_shutdown_tests)
    if(TARGET iron_man_2_ppc_instruction_tests)
        list(APPEND _cpu_runtime_tests iron_man_2_ppc_instruction_tests)
    endif()
    im2_add_test_group(iron_man_2_cpu_runtime_group ${_cpu_runtime_tests})
    im2_add_test_group(iron_man_2_gpu_performance_group iron_man_2_gpu_performance_tests
        iron_man_2_gpu_presentation_tests)
    im2_add_test_group(iron_man_2_linux_vulkan_parity_group iron_man_2_linux_vulkan_parity_tests
        iron_man_2_shader_storage_tests)
    im2_add_test_group(iron_man_2_advanced_graphics_group iron_man_2_advanced_graphics_tests)
    im2_add_test_group(iron_man_2_display_timing_group iron_man_2_display_timing_tests
        iron_man_2_guest_timing_fixture_tests iron_man_2_flight_fixture_tests iron_man_2_render_scale_tests)
    im2_add_test_group(iron_man_2_input_controller_group iron_man_2_input_controller_tests
        iron_man_2_input_deadlock_tests iron_man_2_input_deadlock_baseline_tests ${_input_sdl_device_tests})
    im2_add_test_group(iron_man_2_launcher_parity_group iron_man_2_launcher_parity_tests
        iron_man_2_skip_intro_fixture_tests)
    im2_add_test_group(iron_man_2_launcher_robustness_group iron_man_2_launcher_robustness_tests)
    im2_add_test_group(iron_man_2_localization_group iron_man_2_localization_tests)
    im2_add_test_group(iron_man_2_gameplay_qol_group iron_man_2_gameplay_qol_tests)
    im2_add_test_group(iron_man_2_updater_hardening_group ${_updater_hardening_tests})
    im2_add_test_group(iron_man_2_bug_report_feedback_group ${_bug_report_feedback_tests})
    im2_add_test_group(iron_man_2_build_test_release_hardening_group iron_man_2_build_release_hardening_tests
        iron_man_2_shader_storage_tests)
    add_executable(iron_man_2_settings_migration_tests tests/settings_migration_tests.cpp)
    target_include_directories(iron_man_2_settings_migration_tests PRIVATE src tests)
    target_sources(iron_man_2_settings_migration_tests PRIVATE src/settings_file.cpp)
    target_compile_definitions(iron_man_2_settings_migration_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_settings_migration_tests PRIVATE iron_man_2_common_core im2::sdk Threads::Threads)
    add_test(NAME iron_man_2_settings_migration_tests COMMAND iron_man_2_settings_migration_tests)
    set_tests_properties(iron_man_2_settings_migration_tests PROPERTIES LABELS "rexglue-sdk-migration" TIMEOUT 60)

    function(im2_target_links_sdk target out)
        set(_pending ${target})
        set(_seen)
        while(_pending)
            list(POP_FRONT _pending _t)
            if(_t IN_LIST _seen OR NOT TARGET ${_t})
                continue()
            endif()
            list(APPEND _seen ${_t})
            get_target_property(_type ${_t} TYPE)
            if(_t STREQUAL "im2_sdk" OR _t STREQUAL "im2::sdk")
                set(${out} TRUE PARENT_SCOPE)
                return()
            endif()
            foreach(_prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                get_target_property(_deps ${_t} ${_prop})
                if(_deps)
                    list(APPEND _pending ${_deps})
                endif()
            endforeach()
        endwhile()
        set(${out} FALSE PARENT_SCOPE)
    endfunction()

    im2_add_test_group(iron_man_2_rexglue_sdk_migration_group iron_man_2_settings_migration_tests
        iron_man_2_session_log_tests iron_man_2_session_lifecycle_tests iron_man_2_skip_intro_fixture_tests
        iron_man_2_physical_heap_stress iron_man_2_offline_save_tests iron_man_2_render_scale_tests)
    foreach(_im2_migration_test IN ITEMS iron_man_2_runtime_identity_tests iron_man_2_session_log_tests
            iron_man_2_session_lifecycle_tests iron_man_2_skip_intro_fixture_tests iron_man_2_physical_heap_stress
            iron_man_2_offline_save_tests iron_man_2_render_scale_tests)
        if(TEST ${_im2_migration_test})
            set_property(TEST ${_im2_migration_test} APPEND PROPERTY LABELS "rexglue-sdk-migration")
        endif()
    endforeach()
    if(WIN32 AND EXISTS "${PROJECT_SOURCE_DIR}/generated/default/sources.cmake")
        include(cmake/GuestObjects.cmake)
        include("${PROJECT_SOURCE_DIR}/generated/default/sources.cmake")
        list(FILTER GENERATED_SOURCES INCLUDE REGEX "_(init|register|recomp[.]0)[.]cpp$")
        im2_add_guest_objects(iron_man_2_guest_compile_check "${PROJECT_SOURCE_DIR}/generated/default"
            ${GENERATED_SOURCES})
        add_dependencies(iron_man_2_rexglue_sdk_migration_group iron_man_2_guest_compile_check)
    endif()
    # Every test program that loads SDK modules finds them beside itself, as the game does.
    get_directory_property(_im2_all_targets BUILDSYSTEM_TARGETS)
    foreach(_im2_target IN LISTS _im2_all_targets)
        get_target_property(_im2_type ${_im2_target} TYPE)
        if(_im2_type STREQUAL "EXECUTABLE" AND _im2_target MATCHES "^iron_man_2_.*(_tests|_stress|_marker)$")
            im2_target_links_sdk(${_im2_target} _im2_links)
            if(_im2_links)
                rexglue_configure_target(${_im2_target})
            endif()
        endif()
    endforeach()
endif()
