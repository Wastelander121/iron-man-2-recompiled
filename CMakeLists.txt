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

# Session, crash and diagnostics code shared by the launcher and its headless tests.
add_library(iron_man_2_common_core STATIC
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
    src/system_info.cpp
    src/updater/sha256.cpp
    src/updater/update_paths.cpp
    src/vulkan_layer_policy.cpp)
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

# The frame-rate hook overrides a generated weak alias; the game and its fixture pull it from this archive alike.
add_library(iron_man_2_frame_rate STATIC src/frame_rate.cpp)
target_include_directories(iron_man_2_frame_rate PUBLIC src)
target_link_libraries(iron_man_2_frame_rate PUBLIC rex::runtime)

add_library(iron_man_2_skip_intro STATIC src/skip_intro.cpp)
target_include_directories(iron_man_2_skip_intro PUBLIC src)
target_link_libraries(iron_man_2_skip_intro PUBLIC rex::runtime)

add_library(iron_man_2_ultrawide_diagnostics STATIC src/ultrawide_diagnostics.cpp)
target_include_directories(iron_man_2_ultrawide_diagnostics PUBLIC src)
target_link_libraries(iron_man_2_ultrawide_diagnostics PUBLIC rex::runtime)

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

    # Format, build and content diagnostics, locators and the import gate, on synthetic media in temporary
    # directories; the updater's lock is linked to prove both exclude each other.
    add_executable(iron_man_2_install_build_diagnostics_tests tests/install_build_diagnostics_tests.cpp
        src/updater/update_journal.cpp src/updater/sha256.cpp src/updater/update_paths.cpp)
    target_include_directories(iron_man_2_install_build_diagnostics_tests PRIVATE src tests tools/xex-dump)
    target_compile_definitions(iron_man_2_install_build_diagnostics_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_link_libraries(iron_man_2_install_build_diagnostics_tests PRIVATE iron_man_2_installer Threads::Threads)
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

    # Saves, sign-in, profile settings and achievements on the patched runtime: its headers, not the stock ones.
    add_executable(iron_man_2_saves_profiles_achievements_tests tests/saves_profiles_achievements_tests.cpp
        tests/save_persistence_tests.cpp src/user_data.cpp)
    target_include_directories(iron_man_2_saves_profiles_achievements_tests PRIVATE src tests
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include" "${IM2_SDK_DIR}/include"
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_compile_definitions(iron_man_2_saves_profiles_achievements_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_XEX_FILE=\"${PROJECT_SOURCE_DIR}/game/xex/default.xex\"")
    if(MSVC)
        target_compile_options(iron_man_2_saves_profiles_achievements_tests PRIVATE /utf-8)
    endif()
    target_link_libraries(iron_man_2_saves_profiles_achievements_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_saves_profiles_achievements_tests COMMAND iron_man_2_saves_profiles_achievements_tests)
    set_tests_properties(iron_man_2_saves_profiles_achievements_tests PROPERTIES
        LABELS "saves-profiles-achievements;offline-save" TIMEOUT 240)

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

    # The Linux pipeline cache helper is compiled from the patch that ships it, as the Linux GPU plugin builds it.
    set(_vkpc_dir "${CMAKE_CURRENT_BINARY_DIR}/linux-vulkan-parity/include")
    set(_vkpc_header "${_vkpc_dir}/rex/graphics/vulkan/pipeline_cache_blob.h")
    set(_vkpc_patch "${PROJECT_SOURCE_DIR}/patches/rexglue-sdk/0196-vulkan-pipeline-cache-validated-persistence.linux.patch")
    add_custom_command(OUTPUT "${_vkpc_header}"
        COMMAND "${CMAKE_COMMAND}" "-DPATCH=${_vkpc_patch}" "-DFILE=include/rex/graphics/vulkan/pipeline_cache_blob.h"
            "-DOUTPUT=${_vkpc_header}" -P "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        DEPENDS "${_vkpc_patch}" "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        VERBATIM)
    add_executable(iron_man_2_linux_vulkan_parity_tests tests/linux_vulkan_parity_tests.cpp src/vulkan_layer_policy.cpp
        "${_vkpc_header}")
    target_include_directories(iron_man_2_linux_vulkan_parity_tests PRIVATE src tests "${_vkpc_dir}"
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_linux_vulkan_parity_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\"")
    target_link_libraries(iron_man_2_linux_vulkan_parity_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_linux_vulkan_parity_tests COMMAND iron_man_2_linux_vulkan_parity_tests)
    set_tests_properties(iron_man_2_linux_vulkan_parity_tests PROPERTIES LABELS "linux-vulkan-parity" TIMEOUT 180)

    add_executable(iron_man_2_display_timing_tests tests/display_timing_tests.cpp)
    target_include_directories(iron_man_2_display_timing_tests PRIVATE src tests "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include"
        "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include")
    target_compile_definitions(iron_man_2_display_timing_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\""
        "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\""
        "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::runtime>\"")
    target_link_libraries(iron_man_2_display_timing_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_display_timing_tests COMMAND iron_man_2_display_timing_tests)
    set_tests_properties(iron_man_2_display_timing_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

    add_executable(iron_man_2_advanced_graphics_tests tests/advanced_graphics_tests.cpp)
    target_include_directories(iron_man_2_advanced_graphics_tests PRIVATE src tests
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include" "${IM2_SDK_DIR}/include")
    target_compile_definitions(iron_man_2_advanced_graphics_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\""
        "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\"")
    target_link_libraries(iron_man_2_advanced_graphics_tests PRIVATE iron_man_2_common_core rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_advanced_graphics_tests COMMAND iron_man_2_advanced_graphics_tests)
    set_tests_properties(iron_man_2_advanced_graphics_tests PROPERTIES LABELS "advanced-graphics" TIMEOUT 120)

    set(_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/guest-fixtures")
    set(_fixture_sources)
    foreach(_function sub_8241E0A0 sub_823B5318 sub_827D1380 __savegprlr_24 __restgprlr_24
            sub_822A1ED0 sub_822FA3E0 sub_827CD9F0 sub_8229FD78)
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
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_compile_definitions(iron_man_2_guest_timing_fixture_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_FIXTURE_DIR=\"${_fixture_dir}\"")
    target_link_libraries(iron_man_2_guest_timing_fixture_tests PRIVATE iron_man_2_frame_rate rex::runtime Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_guest_timing_fixture_tests)
    add_test(NAME iron_man_2_guest_timing_fixture_tests COMMAND iron_man_2_guest_timing_fixture_tests)
    set_tests_properties(iron_man_2_guest_timing_fixture_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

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
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_compile_definitions(iron_man_2_skip_intro_fixture_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_IMAGE_FILE=\"${PROJECT_SOURCE_DIR}/game/analysis/default.image.bin\""
        "IM2_FIXTURE_DIR=\"${_fixture_dir}/skip-intro\"")
    target_link_libraries(iron_man_2_skip_intro_fixture_tests PRIVATE iron_man_2_skip_intro rex::runtime Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_skip_intro_fixture_tests)
    add_test(NAME iron_man_2_skip_intro_fixture_tests COMMAND iron_man_2_skip_intro_fixture_tests)
    set_tests_properties(iron_man_2_skip_intro_fixture_tests PROPERTIES LABELS "launcher-parity" TIMEOUT 120)

    # The draw utilities live in the GPU plugin, which exports none of them: the test builds them from the patched SDK.
    set(_sdk_source "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src")
    set(_render_scale_sdk_sources "${_sdk_source}/src/graphics/util/draw.cpp" "${_sdk_source}/src/graphics/register_file.cpp"
        "${_sdk_source}/src/graphics/registers.cpp")
    set_source_files_properties(${_render_scale_sdk_sources} PROPERTIES COMPILE_OPTIONS "-w")
    add_executable(iron_man_2_render_scale_tests tests/render_scale_tests.cpp ${_render_scale_sdk_sources})
    target_include_directories(iron_man_2_render_scale_tests PRIVATE src "${_sdk_source}/include" "${IM2_SDK_DIR}/include")
    target_link_libraries(iron_man_2_render_scale_tests PRIVATE rex::runtime Threads::Threads)
    rexglue_apply_target_settings(iron_man_2_render_scale_tests)
    add_test(NAME iron_man_2_render_scale_tests COMMAND iron_man_2_render_scale_tests)
    set_tests_properties(iron_man_2_render_scale_tests PROPERTIES LABELS "display-timing" TIMEOUT 120)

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
            src/imgui_gamepad.cpp src/runtime_sdl.cpp src/sdl_pads.cpp)
        target_include_directories(iron_man_2_input_controller_tests PRIVATE src tests
            "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include" "${IM2_SDK_DIR}/include" "${IM2_TRG_TEST_INCLUDE}")
        target_compile_definitions(iron_man_2_input_controller_tests PRIVATE
            "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\""
            "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\""
            "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::runtime>\"")
        target_link_libraries(iron_man_2_input_controller_tests PRIVATE rex::runtime Threads::Threads)
        add_test(NAME iron_man_2_input_controller_tests COMMAND iron_man_2_input_controller_tests)
        set_tests_properties(iron_man_2_input_controller_tests PROPERTIES LABELS "input-controller" TIMEOUT 120)
    else()
        message(WARNING "TRG Launcher headers not found: the InputController tests are not built")
        add_custom_target(iron_man_2_input_controller_tests
            COMMAND "${CMAKE_COMMAND}" -E echo "TRG Launcher headers not found; set IM2_TRG_LAUNCHER_DIR"
            COMMAND "${CMAKE_COMMAND}" -E false)
    endif()

    # The launcher's pages, drawn headless: needs the whole launcher library, so the TRG Launcher checkout too.
    if(IM2_TRG_TEST_INCLUDE)
        if(NOT TARGET iron_man_2_launcher)
            get_filename_component(IM2_TRG_LAUNCHER_DIR "${IM2_TRG_TEST_INCLUDE}" DIRECTORY)
            include(cmake/Launcher.cmake)
        endif()
        add_executable(iron_man_2_launcher_parity_tests tests/launcher_parity_tests.cpp)
        target_include_directories(iron_man_2_launcher_parity_tests PRIVATE tests "${IM2_SDK_DIR}/include")
        target_compile_definitions(iron_man_2_launcher_parity_tests PRIVATE "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
            "IM2_RUNTIME_FILE=\"$<TARGET_FILE_NAME:rex::runtime>\"")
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
        "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_compile_definitions(iron_man_2_launcher_robustness_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\"")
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
    endif()

    # The real trg-updater against a copied install; the restarted program only writes a marker file.
    if(TARGET trg-updater)
        add_executable(iron_man_2_update_restart_marker WIN32 EXCLUDE_FROM_ALL tests/update_restart_marker.cpp)
        target_link_libraries(iron_man_2_update_restart_marker PRIVATE shell32)
        add_executable(iron_man_2_updater_helper_tests tests/updater_helper_tests.cpp)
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

    # Real SDL virtual controllers. Linux only: SDL's Windows joystick driver always opens a device window.
    set(_input_sdl_device_tests)
    if(NOT WIN32)
        add_executable(iron_man_2_input_sdl_device_tests tests/input_sdl_device_tests.cpp src/controller_db.cpp
            src/imgui_gamepad.cpp src/runtime_sdl.cpp src/sdl_pads.cpp)
        target_include_directories(iron_man_2_input_sdl_device_tests PRIVATE src tests "${IM2_SDK_DIR}/include")
        target_link_libraries(iron_man_2_input_sdl_device_tests PRIVATE rex::runtime Threads::Threads)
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
    set(_ssv_header "${_ssv_dir}/rex/graphics/shader_storage_validation.h")
    set(_ssv_patch "${PROJECT_SOURCE_DIR}/patches/rexglue-sdk/0198-shader-storage-validation.patch")
    add_custom_command(OUTPUT "${_ssv_header}"
        COMMAND "${CMAKE_COMMAND}" "-DPATCH=${_ssv_patch}" "-DFILE=include/rex/graphics/shader_storage_validation.h"
            "-DOUTPUT=${_ssv_header}" -P "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        DEPENDS "${_ssv_patch}" "${PROJECT_SOURCE_DIR}/tests/extract_patch_file.cmake"
        VERBATIM)
    add_executable(iron_man_2_shader_storage_tests tests/shader_storage_tests.cpp "${_ssv_header}")
    target_include_directories(iron_man_2_shader_storage_tests PRIVATE tests "${_ssv_dir}")
    target_compile_definitions(iron_man_2_shader_storage_tests PRIVATE
        "IM2_REPO_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "IM2_PATCH_DIR=\"${PROJECT_SOURCE_DIR}/patches/rexglue-sdk\""
        "IM2_SDK_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src\""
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
            "IM2_SDK_BIN_DIR=\"$<TARGET_FILE_DIR:rex::runtime>\""
            "IM2_RUNTIME_DLL=\"$<TARGET_FILE_NAME:rex::runtime>\"")
        target_link_libraries(iron_man_2_runtime_identity_tests PRIVATE iron_man_2_common_core rex::runtime)
        add_test(NAME iron_man_2_runtime_identity_tests COMMAND iron_man_2_runtime_identity_tests)
        set_tests_properties(iron_man_2_runtime_identity_tests PROPERTIES
            LABELS "offline-save;runtime-memory;gpu-stability;audio-xma;crash-diagnostics;cpu-runtime;gpu-performance;linux-vulkan-parity;display-timing;input-controller;launcher-parity;launcher-robustness;saves-profiles-achievements;updater-hardening;bug-report-feedback;build-test-release-hardening;advanced-graphics" TIMEOUT 60)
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
    im2_add_test_group(iron_man_2_cpu_runtime_group iron_man_2_cpu_runtime_tests iron_man_2_ppc_instruction_tests)
    im2_add_test_group(iron_man_2_gpu_performance_group iron_man_2_gpu_performance_tests)
    im2_add_test_group(iron_man_2_linux_vulkan_parity_group iron_man_2_linux_vulkan_parity_tests
        iron_man_2_shader_storage_tests)
    im2_add_test_group(iron_man_2_advanced_graphics_group iron_man_2_advanced_graphics_tests)
    im2_add_test_group(iron_man_2_display_timing_group iron_man_2_display_timing_tests
        iron_man_2_guest_timing_fixture_tests iron_man_2_render_scale_tests)
    im2_add_test_group(iron_man_2_input_controller_group iron_man_2_input_controller_tests ${_input_sdl_device_tests})
    im2_add_test_group(iron_man_2_launcher_parity_group iron_man_2_launcher_parity_tests
        iron_man_2_skip_intro_fixture_tests)
    im2_add_test_group(iron_man_2_launcher_robustness_group iron_man_2_launcher_robustness_tests)
    im2_add_test_group(iron_man_2_updater_hardening_group ${_updater_hardening_tests})
    im2_add_test_group(iron_man_2_bug_report_feedback_group ${_bug_report_feedback_tests})
    im2_add_test_group(iron_man_2_build_test_release_hardening_group iron_man_2_build_release_hardening_tests
        iron_man_2_shader_storage_tests)
endif()
