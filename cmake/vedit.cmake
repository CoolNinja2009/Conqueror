# The video editor core (docs/plans/m13-video-edit.md), included from CMakeLists.txt.
#
# conq_vedit: the edit list, the keyframe index, the parsers and the plan builder (src/vedit/). It has no Bare code
# and no Windows headers. The tests link it. The test vedit needs no ffmpeg.
# run.c, probe.c and export.c start ffmpeg and ffprobe through the plat_ layer. The test vedit_cut makes its
# fixtures with the ffmpeg that it finds, and returns 77 (skipped) when it finds no ffmpeg or ffprobe.

add_library(conq_vedit STATIC
    src/vedit/edl.c
    src/vedit/keys.c
    src/vedit/parse.c
    src/vedit/enc.c
    src/vedit/graph.c
    src/vedit/plan.c
    src/vedit/project.c
    src/vedit/measure.c
    src/vedit/run.c
    src/vedit/probe.c
    src/vedit/export.c
    src/vedit/journal.c
)
target_include_directories(conq_vedit PUBLIC src/vedit)
target_compile_options(conq_vedit PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_vedit PUBLIC splorer_core)

# The UI of the editor (section 2.9): the workspace, the preview and the export queue (docs/plans/m13-export.md,
# section 2.7), in the Conqueror program.
target_sources(Conqueror PRIVATE src/ui_vedit.c src/ui_vedit_timeline.c src/ui_vedit_panel.c
    src/ui_vedit_sheets.c src/ui_vedit_project.c src/ui_vedit_media.c src/ui_vedit_preview.c src/ui_vedit_export.c)
target_link_libraries(Conqueror PRIVATE conq_vedit)

add_executable(test_vedit tests/test_vedit.c)
target_compile_options(test_vedit PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vedit PRIVATE conq_vedit)
add_test(NAME vedit COMMAND test_vedit)

add_executable(test_vedit_cut tests/test_vedit_cut.c)
target_compile_options(test_vedit_cut PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vedit_cut PRIVATE conq_vedit)
add_test(NAME vedit_cut COMMAND test_vedit_cut)
set_tests_properties(vedit_cut PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# Real exports of each part of the editor, checked with ffprobe and the pixels of the output.
add_executable(test_vedit_make tests/test_vedit_make.c)
target_compile_options(test_vedit_make PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vedit_make PRIVATE conq_vedit)
foreach(part filters join overs music outputs reverse odd keep project)
    add_test(NAME vedit_make_${part} COMMAND test_vedit_make ${part})
    set_tests_properties(vedit_make_${part} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endforeach()

# The failure tests of the export (docs/plans/m13-export.md, step 3). vedit_fake_ffmpeg acts as ffmpeg for some
# cases (section 2.8); the test finds it next to itself. The test returns 77 (skipped) when it finds no ffmpeg or
# ffprobe.
add_executable(vedit_fake_ffmpeg tests/vedit_fake_ffmpeg.c)
target_compile_options(vedit_fake_ffmpeg PRIVATE ${SPLORER_WARNINGS})
add_executable(test_vedit_export tests/test_vedit_export.c)
target_compile_options(test_vedit_export PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vedit_export PRIVATE conq_vedit)
add_dependencies(test_vedit_export vedit_fake_ffmpeg)
add_test(NAME vedit_export COMMAND test_vedit_export)
set_tests_properties(vedit_export PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)

# The bundled ffmpeg (docs/plans/m13-video-edit.md, section 2.8): ffmpeg.exe and ffprobe.exe of an LGPL build by
# BtbN FFmpeg-Builds (the download page of ffmpeg.org links to it). CMake fetches one fixed dated release, checked
# against the SHA-256 in the release's checksums.sha256, and copies the two programs and their DLLs unchanged to
# the folder ffmpeg next to Conqueror.exe (docs/plans/m33-small-setup.md). It is the "shared" build: both programs use
# the same DLLs, so it needs 168 MB and not 268 MB. Each start is about 3 ms slower, measured on 2026-12-31. The portable ZIP ships them with the license file of the zip and third_party/ffmpeg/SOURCE.txt.
# An installed Conqueror downloads its ffmpeg (src/mediaget.h, cmake/media_packages.cmake). When no ffmpeg is there, fs_find_tool looks for one on PATH.
# To update: take a new lgpl-shared zip and its line in checksums.sha256 from https://github.com/BtbN/FFmpeg-Builds/releases
# (a dated autobuild tag, never "latest"). Then update the cache folder name, THIRD_PARTIES.md and SOURCE.txt.
# SPLORER_FFMPEG_DIR names another folder with bin/ffmpeg.exe, bin/ffprobe.exe, their DLLs (none for a static build) and LICENSE.txt.
# SPLORER_SHIP_FFMPEG=OFF leaves ffmpeg out (no download).
option(SPLORER_SHIP_FFMPEG "Fetch the LGPL ffmpeg build and ship it with Conqueror" ON)
set(SPLORER_FFMPEG_DIR "" CACHE PATH "Folder with ffmpeg.exe, ffprobe.exe and their license file (empty: the fetched build)")
set(splorer_ffmpeg_dir "")
if(SPLORER_FFMPEG_DIR)
    set(splorer_ffmpeg_dir "${SPLORER_FFMPEG_DIR}")
elseif(SPLORER_SHIP_FFMPEG AND WIN32)
    # One shared copy for all build folders (the 7-Zip pattern in CMakeLists.txt): the zip is 82 MB. Remove the
    # cache folder to download it again.
    set(SPLORER_DEPS_CACHE "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Shared download and build cache for 7-Zip")
    set(ffmpeg_cache "${SPLORER_DEPS_CACHE}/ffmpeg-n8.1.3-lgpl-shared")
    if(EXISTS "${ffmpeg_cache}/bin/ffmpeg.exe")
        set(FETCHCONTENT_SOURCE_DIR_FFMPEG_BUILD "${ffmpeg_cache}" CACHE PATH "ffmpeg build (the shared cache)" FORCE)
    elseif(FETCHCONTENT_SOURCE_DIR_FFMPEG_BUILD STREQUAL ffmpeg_cache)
        unset(FETCHCONTENT_SOURCE_DIR_FFMPEG_BUILD CACHE)   # the cache folder was removed: download again
    endif()
    FetchContent_Declare(ffmpeg_build
        SOURCE_DIR "${ffmpeg_cache}"
        URL https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-11-30-12-45/ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-shared-8.1.zip
        URL_HASH SHA256=ee25bbe9f737686b2184ff119cada3f3db3371e73d9a5839c63feaee84537d4e
        DOWNLOAD_EXTRACT_TIMESTAMP ON
        SOURCE_SUBDIR no-cmake-build)
    FetchContent_MakeAvailable(ffmpeg_build)
    set(splorer_ffmpeg_dir "${ffmpeg_build_SOURCE_DIR}")
endif()
if(splorer_ffmpeg_dir)
    foreach(name bin/ffmpeg.exe bin/ffprobe.exe LICENSE.txt)
        if(NOT EXISTS "${splorer_ffmpeg_dir}/${name}")
            message(FATAL_ERROR "ffmpeg: ${splorer_ffmpeg_dir}/${name} is not there. Use the folder of an LGPL "
                                "FFmpeg-Builds zip, or -DSPLORER_SHIP_FFMPEG=OFF.")
        endif()
    endforeach()
    file(GLOB splorer_ffmpeg_files "${splorer_ffmpeg_dir}/bin/*.dll")
    list(APPEND splorer_ffmpeg_files "${splorer_ffmpeg_dir}/bin/ffmpeg.exe" "${splorer_ffmpeg_dir}/bin/ffprobe.exe")
    add_custom_command(TARGET Conqueror POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:Conqueror>/ffmpeg
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${splorer_ffmpeg_files} $<TARGET_FILE_DIR:Conqueror>/ffmpeg
        VERBATIM)
endif()
