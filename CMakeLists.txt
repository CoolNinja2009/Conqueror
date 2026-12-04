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

# Everything below the UI: filesystem, shell, address bar. No Bare, so the
# headless tests link it without a window.
add_library(splorer_core STATIC
    src/util.c
    src/fs.c
    src/query.c
    src/addr.c
    src/ops.c
    src/clip.c
)
target_include_directories(splorer_core PUBLIC src)
target_compile_options(splorer_core PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(splorer_core PUBLIC shlwapi shell32 ole32)

add_executable(BareSplorer WIN32
    src/main.c
    src/look.c
    src/shell.c
    src/shell_menu.c
    src/shell_recent.c
    src/tabs.c
    src/ui_chrome.c
    src/ui_side.c
    src/ui_files.c
    src/ui_panels.c
    src/ui_ops.c
    src/ui_transfer.c
    src/ui_home.c
    src/ui_context.c
    src/ui_palette.c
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

# Headless tests (no window, no GPU): address bar rules, directory loading and search,
# run against disposable fixtures under %TEMP%.
enable_testing()
foreach(name addr fs search roots ops transfer)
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
include(FetchContent)
include(cmake/packaging.cmake)
