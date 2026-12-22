# The macOS build uses the same platform headers as the Windows build.
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0)
endif()
set(BARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Bare" CACHE PATH "Path to Bare")
option(CONQUEROR_CORE_ONLY "Build the macOS tests without Bare" OFF)
enable_testing()
enable_language(OBJC)
set(mac_check "${CMAKE_COMMAND}" "-DSRC=${CMAKE_SOURCE_DIR}/src" -P "${CMAKE_SOURCE_DIR}/tools/check_plat.cmake")
add_custom_target(check_plat ALL COMMAND ${mac_check} VERBATIM)
add_test(NAME check_plat COMMAND ${mac_check})
add_library(conqueror_plat STATIC src/plat/mac/file.c)
target_include_directories(conqueror_plat PUBLIC src)
target_compile_options(conqueror_plat PRIVATE -Wall -Wextra -Werror=implicit-function-declaration)

function(mac_test name)
    add_executable(test_${name} tests/test_${name}.c ${ARGN})
    target_include_directories(test_${name} PRIVATE src src/ed src/plat src/play)
    target_link_libraries(test_${name} PRIVATE conqueror_plat)
    add_test(NAME ${name} COMMAND test_${name})
endfunction()
mac_test(cliargs src/cliargs.c)
mac_test(eddiff src/ed/eddiff.c)
mac_test(gitlog src/gitlog.c)
mac_test(vis src/play/vis_opts.c src/play/vis_dsp.c)
mac_test(nexus_art src/nexus_art.c)
mac_test(pickmsg src/pickmsg.c src/json.c)
include(cmake/themes.cmake)
mac_test(theme src/theme.c src/json.c)
target_include_directories(test_theme PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(test_theme PRIVATE "THEME_SCHEMA=\"${CMAKE_SOURCE_DIR}/docs/theme-sdk/theme.schema.json\"")
mac_test(mac_files)
add_library(mac_browser STATIC src/plat/mac/browser.m src/plat/mac/tools.m src/ui_commands.c)
target_link_libraries(mac_browser PUBLIC conqueror_plat "-framework Cocoa" "-framework CoreServices" "-framework UniformTypeIdentifiers")
target_compile_options(mac_browser PRIVATE $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
set(CONQUEROR_UPDATE_URL "" CACHE STRING "Optional HTTPS URL of the Mac version manifest")
if(CONQUEROR_UPDATE_URL)
    if(NOT CONQUEROR_UPDATE_URL MATCHES "^https://[a-zA-Z0-9.-]+/[a-zA-Z0-9_./-]+$")
        message(FATAL_ERROR "Supply an HTTPS URL with a host and a manifest path.")
    endif()
    target_compile_definitions(mac_browser PRIVATE CQ_UPDATE_URL="${CONQUEROR_UPDATE_URL}")
endif()
add_executable(test_mac_browser tests/test_mac_browser.m)
target_link_libraries(test_mac_browser PRIVATE mac_browser)
target_compile_options(test_mac_browser PRIVATE -fobjc-arc)
add_test(NAME mac_browser COMMAND test_mac_browser)
add_test(NAME apfs COMMAND /bin/sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/apfs.sh" $<TARGET_FILE:test_mac_files>)
if(CONQUEROR_CORE_ONLY)
    return()
endif()
add_subdirectory("${BARE_DIR}" bare)
# Bare's public header uses size_t before some translation units include stddef.h.
foreach(lib bare_core bare)
    target_compile_options(${lib} PRIVATE -include stddef.h)
endforeach()
target_compile_options(bare_core PRIVATE -Wno-error=switch)
add_executable(Conqueror MACOSX_BUNDLE src/plat/mac/main.m src/plat/mac/native.m)
add_executable(ConquerorVLC src/plat/mac/vlc.m)
target_compile_options(ConquerorVLC PRIVATE -fobjc-arc)
target_link_libraries(ConquerorVLC PRIVATE "-framework Cocoa" "-framework Metal")
set_target_properties(ConquerorVLC PROPERTIES BUILD_RPATH "/Applications/VLC.app/Contents/MacOS/lib")
add_dependencies(Conqueror ConquerorVLC)
set_property(TARGET Conqueror APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:ConquerorVLC>")
add_custom_command(TARGET Conqueror POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ConquerorVLC>" "$<TARGET_FILE_DIR:Conqueror>"
    COMMAND codesign --force --sign - "$<TARGET_FILE_DIR:Conqueror>/ConquerorVLC" VERBATIM)
target_compile_options(Conqueror PRIVATE -fobjc-arc)
target_link_libraries(Conqueror PRIVATE mac_browser bare "-framework Metal" "-framework QuickLookThumbnailing")
add_dependencies(Conqueror check_plat)
set_target_properties(Conqueror PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER org.conqueror.filemanager
    MACOSX_BUNDLE_BUNDLE_NAME Conqueror
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")

option(CONQUEROR_MAC_HELPERS "Build and bundle universal rg and 7zz" ON)
if(CONQUEROR_MAC_HELPERS)
    set(helpers "${CMAKE_BINARY_DIR}/tools")
    add_custom_command(OUTPUT "${helpers}/rg" "${helpers}/7zz"
        COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tools/mac_helpers.sh" "${helpers}"
        DEPENDS tools/mac_helpers.sh VERBATIM)
    add_custom_target(mac_helpers DEPENDS "${helpers}/rg" "${helpers}/7zz")
    add_test(NAME mac_helpers COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tests/mac_helpers.sh"
        "$<TARGET_FILE_DIR:Conqueror>" "$<TARGET_FILE:test_mac_browser>")
    add_dependencies(Conqueror mac_helpers)
    set_property(TARGET Conqueror APPEND PROPERTY LINK_DEPENDS "${helpers}/rg" "${helpers}/7zz")
    add_custom_command(TARGET Conqueror POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${helpers}/rg" "${helpers}/7zz" "$<TARGET_FILE_DIR:Conqueror>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${helpers}/licenses" "$<TARGET_BUNDLE_CONTENT_DIR:Conqueror>/Resources/Licenses"
        COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:Conqueror>"
        VERBATIM)
    add_custom_target(mac_dmg
        COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tools/mac_package.sh" "$<TARGET_BUNDLE_DIR:Conqueror>/.."
        DEPENDS Conqueror VERBATIM)
endif()
