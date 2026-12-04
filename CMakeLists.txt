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
    target_include_directories(iron_man_2_offline_save_tests PRIVATE src "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_link_libraries(iron_man_2_offline_save_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_offline_save_tests COMMAND iron_man_2_offline_save_tests)
    set_tests_properties(iron_man_2_offline_save_tests PROPERTIES LABELS "offline-save;profile;achievement" TIMEOUT 60)

    add_executable(iron_man_2_physical_heap_stress tests/physical_heap_stress.cpp)
    target_include_directories(iron_man_2_physical_heap_stress PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_compile_options(iron_man_2_physical_heap_stress PRIVATE /utf-8)
    target_link_libraries(iron_man_2_physical_heap_stress PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_physical_heap_stress COMMAND iron_man_2_physical_heap_stress)
    set_tests_properties(iron_man_2_physical_heap_stress PROPERTIES LABELS "physical-heap;runtime-memory" TIMEOUT 120)

    add_executable(iron_man_2_gpu_stability_tests tests/gpu_stability_tests.cpp)
    target_include_directories(iron_man_2_gpu_stability_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/thirdparty/spdlog/include")
    target_link_libraries(iron_man_2_gpu_stability_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_gpu_stability_tests COMMAND iron_man_2_gpu_stability_tests)
    set_tests_properties(iron_man_2_gpu_stability_tests PROPERTIES LABELS "gpu-stability" TIMEOUT 120)

    add_executable(iron_man_2_audio_xma_tests tests/audio_xma_tests.cpp)
    target_include_directories(iron_man_2_audio_xma_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/rexglue/win-amd64/include" "${PROJECT_SOURCE_DIR}/out/rexglue-sdk-src/include")
    target_compile_options(iron_man_2_audio_xma_tests PRIVATE -mssse3)
    target_link_libraries(iron_man_2_audio_xma_tests PRIVATE rex::runtime Threads::Threads)
    add_test(NAME iron_man_2_audio_xma_tests COMMAND iron_man_2_audio_xma_tests)
    set_tests_properties(iron_man_2_audio_xma_tests PROPERTIES LABELS "audio-xma" TIMEOUT 120)
endif()
