set(IM2_TRG_LAUNCHER_DIR "" CACHE PATH "Pinned TRG Launcher checkout")
set(IM2_BUG_REPORT_URL "wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports" CACHE STRING
    "Iron Man 2 Bug Report WebSocket URL")
if(IM2_BUG_REPORT_URL STREQUAL "")
    message(STATUS "IM2_BUG_REPORT_URL: the empty former default is replaced by the Iron Man 2 Worker address")
    set(IM2_BUG_REPORT_URL "wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports" CACHE STRING
        "Iron Man 2 Bug Report WebSocket URL" FORCE)
endif()

find_package(Git REQUIRED)

if(NOT IM2_TRG_LAUNCHER_DIR)
    set(IM2_TRG_LAUNCHER_DIR "${PROJECT_SOURCE_DIR}/third_party/trg-launcher")
endif()
if(NOT EXISTS "${IM2_TRG_LAUNCHER_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set IM2_TRG_LAUNCHER_DIR to the pinned TRG Launcher checkout")
endif()
file(REAL_PATH "${IM2_TRG_LAUNCHER_DIR}" _trg_source)
set(_trg_revision "b384a28c712c9320eea8f9d50639dec49981b6c1")
execute_process(
    COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${_trg_source}" --no-optional-locks
        -C "${_trg_source}" rev-parse HEAD
    OUTPUT_VARIABLE _trg_head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT _trg_head STREQUAL _trg_revision)
    message(FATAL_ERROR "TRG Launcher revision ${_trg_head} must match ${_trg_revision}")
endif()
execute_process(
    COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${_trg_source}" -c core.excludesFile= --no-optional-locks
        -C "${_trg_source}" diff --no-ext-diff --no-textconv --name-only HEAD --
    OUTPUT_VARIABLE _trg_changes OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(_trg_changes)
    message(FATAL_ERROR "TRG Launcher source has local modifications")
endif()

file(GLOB _trg_patches CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/patches/trg-launcher/*.patch")
list(SORT _trg_patches)
set(_trg_inputs "${_trg_revision}")
foreach(_patch IN LISTS _trg_patches)
    file(SHA256 "${_patch}" _hash)
    string(APPEND _trg_inputs ":${_hash}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_trg_patches})
string(SHA256 _trg_fingerprint "${_trg_inputs}")
set(_trg_patched "${CMAKE_CURRENT_BINARY_DIR}/trg-launcher-patched-${_trg_fingerprint}")
if(NOT EXISTS "${_trg_patched}/.patch-stamp")
    file(MAKE_DIRECTORY "${_trg_patched}")
    file(COPY "${_trg_source}/CMakeLists.txt" "${_trg_source}/include" "${_trg_source}/src"
         DESTINATION "${_trg_patched}")
    foreach(_patch IN LISTS _trg_patches)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env
            "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}"
            "${GIT_EXECUTABLE}" -C "${_trg_patched}" apply --check --ignore-whitespace "${_patch}"
            COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env
            "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}"
            "${GIT_EXECUTABLE}" -C "${_trg_patched}" apply --ignore-whitespace "${_patch}"
            COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
    file(WRITE "${_trg_patched}/.patch-stamp" "${_trg_fingerprint}\n")
endif()

add_library(iron_man_2_imgui INTERFACE)
target_link_libraries(iron_man_2_imgui INTERFACE im2::sdk)
set(TRG_LAUNCHER_IMGUI_TARGET iron_man_2_imgui CACHE STRING "" FORCE)
set(TRG_LAUNCHER_STANDALONE OFF CACHE BOOL "" FORCE)
set(TRG_LAUNCHER_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(TRG_LAUNCHER_FETCH_DEPS OFF CACHE BOOL "" FORCE)
add_subdirectory("${_trg_patched}" trg-launcher EXCLUDE_FROM_ALL)
set_target_properties(trg_launcher PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(trg_launcher PRIVATE _CRT_SECURE_NO_WARNINGS)
get_directory_property(_trg_version DIRECTORY "${_trg_patched}" DEFINITION PROJECT_VERSION)

file(GLOB _icons CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/assets/launcher/icons/*.svg")
list(SORT _icons)
set(_icon_list "${CMAKE_CURRENT_BINARY_DIR}/generated/page_icons.txt")
set(_icon_code "${CMAKE_CURRENT_BINARY_DIR}/generated/page_icon_data.cpp")
file(CONFIGURE OUTPUT "${_icon_list}" CONTENT "${_icons}")
add_custom_command(OUTPUT "${_icon_code}"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT_LIST=${_icon_list}" "-DOUTPUT=${_icon_code}"
        -DSYMBOL=kPageIconFiles -P "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
    DEPENDS "${_icon_list}" ${_icons} "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
    VERBATIM)

set(_localization_files
    "${PROJECT_SOURCE_DIR}/localization/pt-BR/sheets/strings.json"
    "${PROJECT_SOURCE_DIR}/localization/pt-BR/achievements.tsv")
set(_localization_list "${CMAKE_CURRENT_BINARY_DIR}/generated/localization_files.txt")
set(_localization_code "${CMAKE_CURRENT_BINARY_DIR}/generated/localization_data.cpp")
file(CONFIGURE OUTPUT "${_localization_list}" CONTENT "${_localization_files}")
add_custom_command(OUTPUT "${_localization_code}"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT_LIST=${_localization_list}" "-DOUTPUT=${_localization_code}"
        -DSYMBOL=kLocalizationFiles -P "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
    DEPENDS "${_localization_list}" ${_localization_files} "${PROJECT_SOURCE_DIR}/src/embed_files.cmake"
    VERBATIM)

add_library(iron_man_2_launcher STATIC
    src/achievements_overlay.cpp
    src/achievement_toast_settings.cpp
    src/controller_db.cpp
    src/display_configuration.cpp
    src/frame_counter.cpp
    src/graphics_adapters.cpp
    src/guest_functions.cpp
    src/imgui_gamepad.cpp
    src/incident_dump.cpp
    src/incident_json.cpp
    src/incident_page.cpp
    src/incident_report.cpp
    src/input_summary.cpp
    src/launcher.cpp
    src/launcher_achievements.cpp
    src/launcher_pacing.cpp
    src/launcher_pages.cpp
    src/legacy_settings.cpp
    src/localization/achievement_text.cpp
    src/localization/game_text.cpp
    src/localization/pt_br_ui_text.cpp
    src/localization/ui_text.cpp
    src/modal_dialog.cpp
    src/my_reports.cpp
    src/pending_report.cpp
    src/online/websocket.cpp
    src/online/websocket_frame.cpp
    src/page_icons.cpp
    src/platform.cpp
    src/port_version.cpp
    src/runtime_sdl.cpp
    src/sdl_pads.cpp
    src/settings.cpp
    src/settings_file.cpp
    src/ui_texture.cpp
    src/update_config.cpp
    src/updater/github_release.cpp
    src/updater/json.cpp
    src/updater/third_party/miniz/miniz.c
    src/updater/update_controller.cpp
    src/updater/update_job.cpp
    src/updater/update_journal.cpp
    src/updater/update_platform.cpp
    src/updater/update_ui.cpp
    src/updater/update_zip.cpp
    src/updater/version.cpp
    src/user_data.cpp
    src/window_host.cpp
    "${_icon_code}"
    "${_localization_code}")
target_include_directories(iron_man_2_launcher PUBLIC src)
target_link_libraries(iron_man_2_launcher PUBLIC iron_man_2_common_logging iron_man_2_common_core iron_man_2_frame_rate
    iron_man_2_ultrawide_diagnostics iron_man_2_skip_intro iron_man_2_gameplay_qol iron_man_2_installer iron_man_2_lzx im2::sdk trg::launcher)
target_link_libraries(iron_man_2_launcher PRIVATE Threads::Threads)
if(WIN32)
    set_source_files_properties(src/updater/third_party/miniz/miniz.c PROPERTIES
        COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/UWIN32_LEAN_AND_MEAN,-UWIN32_LEAN_AND_MEAN>")
endif()
target_compile_definitions(iron_man_2_launcher PRIVATE
    "IM2_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}"
    "IM2_VERSION_MINOR=${PROJECT_VERSION_MINOR}"
    "IM2_VERSION_PATCH=${PROJECT_VERSION_PATCH}"
    "IM2_TRG_VERSION=\"${_trg_version}\""
    # IM2_UPDATE_TEST* overrides for manual updater testing; release packages are built as Release.
    $<$<NOT:$<CONFIG:Release>>:IM2_UPDATE_TEST_OVERRIDES>)

if(IM2_BUG_REPORT_URL)
    string(TOLOWER "${IM2_BUG_REPORT_URL}" _incident_url)
    if(_incident_url MATCHES "^wss://(tmnt|odin-sphere|shadow|13-sentinels|cfb|alienation|dcp|sons-of-sparta)-")
        message(FATAL_ERROR "IM2_BUG_REPORT_URL must use a dedicated Iron Man 2 endpoint")
    endif()
    if(NOT (IM2_BUG_REPORT_URL MATCHES "^wss://[A-Za-z0-9.-]+(:[0-9]+)?/reports$"
            OR IM2_BUG_REPORT_URL MATCHES "^ws://(localhost|127[.]0[.]0[.]1):[0-9]+/reports$"))
        message(FATAL_ERROR "IM2_BUG_REPORT_URL must point to the Iron Man 2 /reports WebSocket route")
    endif()
    target_compile_definitions(iron_man_2_launcher PRIVATE "IM2_BUG_REPORT_URL=\"${IM2_BUG_REPORT_URL}\"")
endif()

if(WIN32)
    target_sources(iron_man_2_launcher PRIVATE src/clipboard_win32.cpp src/online/websocket_win.cpp)
    target_link_libraries(iron_man_2_launcher PRIVATE shcore synchronization dxgi shell32 winhttp ws2_32 bcrypt)
    # Identifies a shipped executable in its file properties.
    function(im2_add_version_resource target description)
        set(IM2_INTERNAL_NAME "${target}")
        set(IM2_FILE_DESCRIPTION "${description}")
        set(IM2_VERSION_COMMA "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
        set(_resource "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
        configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/iron_man_2_version.rc.in" "${_resource}" @ONLY)
        add_library(${target}_version_info OBJECT EXCLUDE_FROM_ALL "${_resource}")
        target_link_libraries(${target} PRIVATE ${target}_version_info)
    endfunction()
    # Release packages ship tools\build-updater.ps1's build of these sources instead of this target.
    set(IM2_UPDATER_HELPER_SOURCES
        src/updater/helper_main.cpp
        src/updater/install_transaction.cpp
        src/updater/sha256.cpp
        src/updater/update_job.cpp
        src/updater/update_journal.cpp
        src/updater/update_paths.cpp
        src/updater/update_platform.cpp)
    add_executable(trg-updater WIN32 EXCLUDE_FROM_ALL ${IM2_UPDATER_HELPER_SOURCES})
    target_include_directories(trg-updater PRIVATE src)
    target_compile_definitions(trg-updater PRIVATE IM2_UPDATER_HELPER_BUILD=1)
    target_link_libraries(trg-updater PRIVATE shell32)
    set_target_properties(trg-updater PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    im2_add_version_resource(trg-updater "Iron Man 2 Recompiled Updater")
else()
    target_sources(iron_man_2_launcher PRIVATE src/clipboard_sdl.cpp src/online/websocket_posix.cpp)
    target_link_libraries(iron_man_2_launcher PRIVATE ${CMAKE_DL_LIBS})
endif()

set(_staged_launcher_assets)
foreach(_name IN ITEMS sponsor-heart.png header-art.png)
    set(_asset "${PROJECT_SOURCE_DIR}/assets/launcher/${_name}")
    set(_staged "${CMAKE_CURRENT_BINARY_DIR}/assets/launcher/${_name}")
    add_custom_command(OUTPUT "${_staged}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/assets/launcher"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_asset}" "${_staged}"
        DEPENDS "${_asset}" VERBATIM)
    list(APPEND _staged_launcher_assets "${_staged}")
    install(FILES "${_asset}" DESTINATION assets/launcher)
endforeach()
add_custom_target(iron_man_2_launcher_assets DEPENDS ${_staged_launcher_assets})
add_dependencies(iron_man_2_launcher iron_man_2_launcher_assets)
