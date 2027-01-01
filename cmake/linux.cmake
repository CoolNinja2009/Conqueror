# The Linux version: the programs and the tests. CMakeLists.txt includes this file after the libraries that all systems
# share (Bare, SQLite, the editor, libyaml, Lua, the platform layer and splorer_core).

enable_testing()
add_custom_target(check_plat ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plat.cmake
    COMMENT "Checking the rules of src/plat/" VERBATIM)
add_dependencies(splorer_core check_plat)
add_test(NAME check_plat COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
         -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plat.cmake)
add_custom_target(check_text ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
            -DNSIS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/NSIS.template.in -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_text.cmake
    COMMENT "Checking the text that users read" VERBATIM)
add_test(NAME check_text COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
         -DNSIS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/NSIS.template.in -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_text.cmake)

add_executable(Conqueror ${conqueror_ui_sources})
target_compile_definitions(Conqueror PRIVATE "CONQUEROR_VERSION=\"${CONQUEROR_RELEASE}\"" "CONQUEROR_UPDATE_REPO=\"${CONQUEROR_UPDATE_REPO}\"")
if(CONQUEROR_DEV_TOOLS)
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_DEV_TOOLS=1)   # CONQUEROR_GAMES_ROOT and the sample data
endif()
target_compile_options(Conqueror PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(Conqueror PRIVATE splorer_core conqueror_sdl bare conq_editor)
if(TARGET bare_cli)                       # bare next to the programs, where the hidden tests look for it
    set_target_properties(bare_cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    add_dependencies(Conqueror bare_cli)
endif()
bare_add_shaders(Conqueror OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/timeline_shaders.h SOURCES
    src/shaders/timeline.glsl
    src/shaders/timeline_resolve.glsl
    src/shaders/storage.glsl
)

add_executable(ConquerorPlayer src/play/play.c src/play/ui.c src/play/mpvlib.c src/play/thumbs.c src/play/opts.c src/play/picture.c src/mediatools.c)
target_compile_options(ConquerorPlayer PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorPlayer PRIVATE conqueror_sdl bare)
include(cmake/vis.cmake)
include(cmake/covers.cmake)
include(cmake/themes.cmake)
target_include_directories(Conqueror PRIVATE ${CMAKE_BINARY_DIR}/generated)
include(cmake/vedit.cmake)

include(cmake/linux_tests.cmake)
include(cmake/play.cmake)
# The headless tests. The list has no test of a part that only Windows has (goz, fm, dialogs).
add_executable(ConquerorAdmin src/plat/linux/apps/admin_helper.c)      # one operation with pkexec
target_compile_options(ConquerorAdmin PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorAdmin PRIVATE splorer_core)
add_dependencies(Conqueror ConquerorAdmin)
add_executable(ConquerorOpen src/plat/linux/apps/open_helper.c)        # folders and "Show in folder" of other programs (D-Bus)
target_compile_options(ConquerorOpen PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorOpen PRIVATE conqueror_plat)
add_dependencies(Conqueror ConquerorOpen)

foreach(name addr cliargs fs names search roots ops transfer rename arcpath arctools arc dirsize sizes treecache db watch media player mpvlib_place plat commands rules script edlibs edfile edsearch edsyntax eddiff edmarks edrecover edwords edlsp edconfig edmd edfixture edwatch edbig compare tags quick hashes term git gitlog gitedit recover workspace plugins portable theme side_tree clean cleanmap clean_run nexus_art cardfacts facts pics pickmsg persona repos libname library games games_online disks disks_job disks_queue disks_hist disks_doc disks_read copy_jobs disk_images disk_write disk_found pc_start wipe disk_tasks disk_trial profiles sidebar viewrule storehist storescan netboot shutjobs image_remote clone_trial disk_pools disk_newpc xferstat dlopts update panes)
    conqueror_test_source(test_${name} source)
    add_executable(test_${name} ${source})
    target_include_directories(test_${name} PRIVATE tests tests/posix)
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS} -Wno-format)     # DWORD has 32 bits here
    target_link_libraries(test_${name} PRIVATE splorer_core)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()
target_include_directories(test_theme PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(test_theme PRIVATE "THEME_SCHEMA=\"${CMAKE_SOURCE_DIR}/docs/theme-sdk/theme.schema.json\"")
set_tests_properties(edsyntax PROPERTIES RUN_SERIAL TRUE)      # it measures milliseconds
set_tests_properties(clean_run PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
include(cmake/linux_archives.cmake)
include(cmake/linux_tools.cmake)
include(cmake/linux_rust.cmake)
if(TARGET ConquerorArc)
    add_dependencies(test_arc ConquerorArc)
endif()
conqueror_test_source(clean_stub source)
add_executable(clean_stub ${source})
target_include_directories(clean_stub PRIVATE tests tests/posix)
target_link_libraries(clean_stub PRIVATE conqueror_plat)
add_dependencies(test_clean_run clean_stub)
add_dependencies(test_recover ConquerorAdmin)
conqueror_test_source(disks_stub source)      # a program in the place of the disk engine: it writes to no disk
add_executable(disks_stub ${source})
target_include_directories(disks_stub PRIVATE tests tests/posix)
target_link_libraries(disks_stub PRIVATE conqueror_plat)
add_dependencies(test_disks_job disks_stub)
set_tests_properties(disks_job PROPERTIES SKIP_RETURN_CODE 77)      # without CONQUEROR_DEV_TOOLS
target_compile_options(test_disks PRIVATE -Wno-unused-function)     # it needs no fixture folder
conqueror_disks_fake(test_disks_job ${CMAKE_CURRENT_SOURCE_DIR}/tests/disks_fake.c)
conqueror_test_convert(test_covers test_vis test_vis_script test_vis_ffmpeg test_vedit test_vedit_cut test_vedit_export vedit_fake_ffmpeg)
target_link_libraries(vedit_fake_ffmpeg PRIVATE conqueror_plat)
foreach(name linux fileops linux_disks)
    add_executable(test_${name} tests/posix/test_${name}.c)
    target_include_directories(test_${name} PRIVATE tests tests/posix src/plat/posix src/plat/linux)
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS} -Wno-format)
    target_link_libraries(test_${name} PRIVATE splorer_core)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()
# test_linux_disks: UDisks2 is a small copy in the test, on a bus of its own. 77: no dbus-daemon. tools/linux/test_disks.sh uses the real UDisks2.
set_tests_properties(linux_disks PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)

include(cmake/instant.cmake)      # ConquerorInstant and its tests
include(cmake/seeds.cmake)        # ConquerorSeeds and its tests

# No program that ships holds a folder of this computer. It reads the programs, so it comes after all of them.
set(path_checked)
if(TARGET ConquerorRemote)
    list(APPEND path_checked ${remote_exe})
endif()
if(TARGET ConquerorDisk)
    list(APPEND path_checked ${disk_exe})
endif()
if(TARGET ConquerorDiskWrite)
    list(APPEND path_checked ${disk_write_exe})
endif()
if(TARGET Ravager)
    list(APPEND path_checked ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager)
endif()
conqueror_source_paths_test(
    TARGETS Conqueror ConquerorPlayer ConquerorDoc ConquerorArc ConquerorInstant ConquerorSeeds ConquerorOpen ConquerorAdmin
    FILES ${path_checked})
