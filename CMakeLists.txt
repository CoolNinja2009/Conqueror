cmake_minimum_required(VERSION 3.24)
project(Conqueror VERSION 0.2.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "Conqueror is a Windows application")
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
    src/catalog.c
    src/ops.c
    src/rename.c
    src/arcpath.c
    src/dirsize.c
    src/sizes.c
    src/clip.c
    src/clipboard_files.c
    src/db.c
    src/goz.c
    src/watch.c
    src/media.c
    src/posters.c
    src/player.c
)
target_include_directories(splorer_core PUBLIC src)
target_compile_options(splorer_core PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(splorer_core PUBLIC shlwapi shell32 ole32 uuid advapi32 bcrypt windowscodecs gdi32 sqlite3)

add_executable(Conqueror WIN32
    src/main.c
    src/look.c
    src/shell.c
    src/shell_menu.c
    src/shell_recent.c
    src/pins.c
    src/session.c
    src/views.c
    src/history.c
    src/search_roots.c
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
    src/ui_settings.c
    src/ui_sizes.c
    src/ui_getplayer.c
    src/play/mpvlib.c
    src/play/thumbs.c
    src/app.rc
)
target_compile_options(Conqueror PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(Conqueror PRIVATE splorer_core bare comctl32 uxtheme dwmapi advapi32 user32 gdi32)
if(MSVC)
    target_link_options(Conqueror PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)   # app.rc carries ours
else()
    target_link_options(Conqueror PRIVATE -mwindows)
endif()

# Conqueror Player (src/play): libmpv with controls drawn by Bare. It loads libmpv-2.dll at run time from next to
# itself, so it builds without it; SPLORER_LIBMPV_DIR (a folder with libmpv-2.dll, such as shinchiro's
# mpv-dev-x86_64 build) is copied next to it, and the installer ships it.
add_executable(ConquerorPlayer WIN32 src/play/play.c src/play/ui.c src/play/mpvlib.c src/play/thumbs.c src/play/opts.c src/app.rc)
target_compile_options(ConquerorPlayer PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorPlayer PRIVATE bare dwmapi shell32 user32 gdi32)
# The executable icon is tracked. The optional in-app artwork is generated locally.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico")
    target_compile_definitions(Conqueror PRIVATE SPLORER_HAS_ICON)
    target_compile_definitions(ConquerorPlayer PRIVATE SPLORER_HAS_ICON)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png")
    target_compile_definitions(Conqueror PRIVATE SPLORER_HAS_BRAND)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png")
endif()
if(MSVC)
    target_link_options(ConquerorPlayer PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)
else()
    target_link_options(ConquerorPlayer PRIVATE -mwindows)
endif()
add_dependencies(Conqueror ConquerorPlayer)
set(SPLORER_LIBMPV_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../libmpv" CACHE PATH "Folder with libmpv-2.dll to ship with the player")
if(EXISTS "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
    add_custom_command(TARGET ConquerorPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPLORER_LIBMPV_DIR}/libmpv-2.dll" $<TARGET_FILE_DIR:ConquerorPlayer>
        VERBATIM)
endif()

# ripgrep (MIT or Unlicense) for searching inside files: Conqueror runs rg.exe from beside Conqueror.exe, and the
# installer ships it with its license files. By default CMake fetches ripgrep's official Windows release, checked
# against the SHA-256 published next to it. To update: take the new zip and its .sha256 from
# https://github.com/BurntSushi/ripgrep/releases, and keep the version in THIRD_PARTIES.md in step.
# SPLORER_RG_EXE names another rg.exe (its license files beside it); SPLORER_SHIP_RG=OFF leaves ripgrep out.
option(SPLORER_SHIP_RG "Fetch ripgrep and ship it with Conqueror" ON)
set(SPLORER_RG_EXE "" CACHE FILEPATH "rg.exe to ship next to Conqueror.exe (empty: the fetched release)")
set(splorer_rg "")
if(SPLORER_RG_EXE)
    set(splorer_rg "${SPLORER_RG_EXE}")
elseif(SPLORER_SHIP_RG)
    FetchContent_Declare(ripgrep
        URL https://github.com/BurntSushi/ripgrep/releases/download/16.0.0/ripgrep-16.0.0-x86_64-pc-windows-msvc.zip
        URL_HASH SHA256=f418ae83e63046a94a7b5f3a44bf3a169f66e689164856ecee02547131c73931
        DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(ripgrep)
    set(splorer_rg "${ripgrep_SOURCE_DIR}/rg.exe")
endif()
if(splorer_rg)
    if(NOT EXISTS "${splorer_rg}")
        message(FATAL_ERROR "ripgrep: ${splorer_rg} doesn't exist")
    endif()
    add_custom_command(TARGET Conqueror POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${splorer_rg}" $<TARGET_FILE_DIR:Conqueror>
        VERBATIM)
endif()

# The VLC playback helper (src/vlc_helper.c). It loads LibVLC 3 at run time, so it builds without VLC. It finds
# LibVLC in a vlc folder next to it, else in an installed VLC. To ship one: -DSPLORER_VLC_RUNTIME=<a VLC 3.0
# folder, such as the one in vlc-3.0.x-win64.zip>. Its libvlc.dll, libvlccore.dll, plugins and license notice are
# copied to bin/vlc, and plugins.dat is made there with vlc-cache-gen.
add_executable(ConquerorVLC WIN32 src/vlc_helper.c)
target_compile_options(ConquerorVLC PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorVLC PRIVATE user32 gdi32 shell32 advapi32)
if(NOT MSVC)
    target_link_options(ConquerorVLC PRIVATE -municode -mwindows)
endif()
add_dependencies(Conqueror ConquerorVLC)
set(SPLORER_VLC_RUNTIME "" CACHE PATH "VLC 3.0 folder to ship as bin/vlc (empty: use an installed VLC)")
if(SPLORER_VLC_RUNTIME)
    foreach(f libvlc.dll libvlccore.dll plugins COPYING.txt vlc-cache-gen.exe)
        if(NOT EXISTS "${SPLORER_VLC_RUNTIME}/${f}")
            message(FATAL_ERROR "SPLORER_VLC_RUNTIME: ${f} isn't in ${SPLORER_VLC_RUNTIME}")
        endif()
    endforeach()
    set(vlc_out ${CMAKE_BINARY_DIR}/bin/vlc)
    add_custom_command(OUTPUT ${vlc_out}/plugins/plugins.dat
        COMMAND ${CMAKE_COMMAND} -E make_directory ${vlc_out}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPLORER_VLC_RUNTIME}/libvlc.dll"
                "${SPLORER_VLC_RUNTIME}/libvlccore.dll" "${SPLORER_VLC_RUNTIME}/COPYING.txt" ${vlc_out}
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${SPLORER_VLC_RUNTIME}/plugins" ${vlc_out}/plugins
        COMMAND "${SPLORER_VLC_RUNTIME}/vlc-cache-gen.exe" ${vlc_out}/plugins
        COMMENT "Copying the VLC runtime to bin/vlc" VERBATIM)
    add_custom_target(vlc_runtime ALL DEPENDS ${vlc_out}/plugins/plugins.dat)
    add_dependencies(ConquerorVLC vlc_runtime)
endif()

# Headless tests (no window, no GPU): address bar rules, directory loading and search,
# run against disposable fixtures under %TEMP%.
enable_testing()
foreach(name addr fs search roots ops transfer rename arcpath dirsize sizes db goz watch media player)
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
