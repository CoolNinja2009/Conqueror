cmake_minimum_required(VERSION 3.24)
project(BareSplorer VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "BareSplorer is a Windows application")
endif()

# Bare lives next to this repository by default (../Bare).
set(BARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Bare" CACHE PATH "Path to the Bare framework")
add_subdirectory(${BARE_DIR} bare)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    set(SPLORER_WARNINGS /W4 /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    set(SPLORER_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wno-missing-field-initializers
        -Wno-format-truncation)   # display strings are cut on purpose (snprintf into fixed buffers)
endif()
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)

# SQLite for saved state (settings, pins, tabs, views, history), fetched at configure time and checked
# against the SHA3-256 that sqlite.org publishes. To update: take the new zip's path and hash from the
# CSV at the bottom of https://sqlite.org/download.html, and keep the version in THIRD_PARTIES.md in step.
include(FetchContent)
FetchContent_Declare(sqlite
    URL https://sqlite.org/2026/sqlite-amalgamation-3540100.zip
    URL_HASH SHA3_256=92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(sqlite)
add_library(sqlite3 STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC ${sqlite_SOURCE_DIR})
# One connection, used only by db.c's writer thread. The rest follows sqlite.org's recommended options.
target_compile_definitions(sqlite3 PRIVATE
    SQLITE_THREADSAFE=2 SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    SQLITE_DEFAULT_FOREIGN_KEYS=1 SQLITE_LIKE_DOESNT_MATCH_BLOBS SQLITE_MAX_EXPR_DEPTH=0
    SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_USE_ALLOCA SQLITE_WIN32_MALLOC)
if(MSVC)
    target_compile_options(sqlite3 PRIVATE /W0 /utf-8)
else()
    target_compile_options(sqlite3 PRIVATE -w)
endif()

# Everything below the UI: filesystem, shell, address bar. No Bare, so the
# headless tests link it without a window.
add_library(splorer_core STATIC
    src/util.c
    src/fs.c
    src/query.c
    src/addr.c
    src/ops.c
    src/rename.c
    src/clip.c
    src/db.c
    src/goz.c
    src/watch.c
    src/media.c
    src/player.c
)
target_include_directories(splorer_core PUBLIC src)
target_compile_options(splorer_core PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(splorer_core PUBLIC shlwapi shell32 ole32 uuid advapi32 bcrypt sqlite3)

add_executable(BareSplorer WIN32
    src/main.c
    src/look.c
    src/shell.c
    src/shell_menu.c
    src/shell_recent.c
    src/pins.c
    src/session.c
    src/views.c
    src/history.c
    src/tabs.c
    src/ui_chrome.c
    src/ui_side.c
    src/ui_files.c
    src/ui_panels.c
    src/ui_ops.c
    src/ui_transfer.c
    src/ui_dnd.c
    src/ui_nav.c
    src/ui_rename.c
    src/ui_home.c
    src/ui_context.c
    src/ui_palette.c
    src/ui_history.c
    src/ui_getplayer.c
    src/play/mpvlib.c
    src/play/thumbs.c
    src/app.rc
)
target_compile_options(BareSplorer PRIVATE ${SPLORER_WARNINGS})
# The icon, once tools/make_icon.py has made it from res/icon.png (until then: the built-in glyph).
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/res/BareSplorer.ico AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png)
    target_compile_definitions(BareSplorer PRIVATE SPLORER_HAS_ICON)
    set_source_files_properties(src/app.rc PROPERTIES OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/res/BareSplorer.ico;${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png")
endif()
target_link_libraries(BareSplorer PRIVATE splorer_core bare comctl32 uxtheme dwmapi advapi32 user32 gdi32)
if(MSVC)
    target_link_options(BareSplorer PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)   # app.rc carries ours
else()
    target_link_options(BareSplorer PRIVATE -mwindows)
endif()

# BareSplorer Player (src/play): libmpv with controls drawn by Bare. It loads libmpv-2.dll at run time from next to
# itself, so it builds without it; SPLORER_LIBMPV_DIR (a folder with libmpv-2.dll, such as shinchiro's
# mpv-dev-x86_64 build) is copied next to it, and the installer ships it.
add_executable(BareSplorerPlayer WIN32 src/play/play.c src/play/ui.c src/play/mpvlib.c src/play/thumbs.c src/play/opts.c src/app.rc)
target_compile_options(BareSplorerPlayer PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(BareSplorerPlayer PRIVATE bare dwmapi shell32 user32 gdi32)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/res/BareSplorer.ico AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png)
    target_compile_definitions(BareSplorerPlayer PRIVATE SPLORER_HAS_ICON)
endif()
if(MSVC)
    target_link_options(BareSplorerPlayer PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)
else()
    target_link_options(BareSplorerPlayer PRIVATE -mwindows)
endif()
add_dependencies(BareSplorer BareSplorerPlayer)
set(SPLORER_LIBMPV_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../libmpv" CACHE PATH "Folder with libmpv-2.dll to ship with the player")
if(EXISTS "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
    add_custom_command(TARGET BareSplorerPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPLORER_LIBMPV_DIR}/libmpv-2.dll" $<TARGET_FILE_DIR:BareSplorerPlayer>
        VERBATIM)
endif()

# The VLC playback helper (src/vlc_helper.c). It loads LibVLC 3 at run time, so it builds without VLC. It finds
# LibVLC in a vlc folder next to it, else in an installed VLC. To ship one: -DSPLORER_VLC_RUNTIME=<a VLC 3.0
# folder, such as the one in vlc-3.0.x-win64.zip>. Its libvlc.dll, libvlccore.dll, plugins and license notice are
# copied to bin/vlc, and plugins.dat is made there with vlc-cache-gen.
add_executable(BareSplorerVLC WIN32 src/vlc_helper.c)
target_compile_options(BareSplorerVLC PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(BareSplorerVLC PRIVATE user32 gdi32 shell32 advapi32)
if(NOT MSVC)
    target_link_options(BareSplorerVLC PRIVATE -municode -mwindows)
endif()
add_dependencies(BareSplorer BareSplorerVLC)
set(SPLORER_VLC_RUNTIME "" CACHE PATH "VLC 3.0 folder to ship as bin/vlc (empty: use an installed VLC)")
if(SPLORER_VLC_RUNTIME)
    foreach(f libvlc.dll libvlccore.dll plugins COPYING.txt vlc-cache-gen.exe)
        if(NOT EXISTS "${SPLORER_VLC_RUNTIME}/${f}")
            message(FATAL_ERROR "SPLORER_VLC_RUNTIME: ${f} isn't in ${SPLORER_VLC_RUNTIME}")
        endif()
    endforeach()
    set(vlc_out ${CMAKE_BINARY_DIR}/bin/vlc)
    add_custom_command(OUTPUT ${vlc_out}/plugins/plugins.dat
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPLORER_VLC_RUNTIME}/libvlc.dll"
                "${SPLORER_VLC_RUNTIME}/libvlccore.dll" "${SPLORER_VLC_RUNTIME}/COPYING.txt" ${vlc_out}
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${SPLORER_VLC_RUNTIME}/plugins" ${vlc_out}/plugins
        COMMAND "${SPLORER_VLC_RUNTIME}/vlc-cache-gen.exe" ${vlc_out}/plugins
        COMMENT "Copying the VLC runtime to bin/vlc" VERBATIM)
    add_custom_target(vlc_runtime ALL DEPENDS ${vlc_out}/plugins/plugins.dat)
endif()

# Headless tests (no window, no GPU): address bar rules, directory loading and search,
# run against disposable fixtures under %TEMP%.
enable_testing()
foreach(name addr fs search roots ops transfer db goz watch media player)
    add_executable(test_${name} tests/test_${name}.c)
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_${name} PRIVATE splorer_core)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()

# Large-folder benchmark: bench_fs <folder> (make one with tools/make_fixture.ps1).
add_executable(bench_fs tests/bench_fs.c)
target_compile_options(bench_fs PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(bench_fs PRIVATE splorer_core)

# The setup wizard (cpack -C Release, or tools/make_installer.ps1).
include(cmake/packaging.cmake)
