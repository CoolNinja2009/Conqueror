# The installer: `cpack -C Release` in an MSVC build folder makes Conqueror-<version>-setup.exe with
# NSIS (cmake/NSIS.template.in is the wizard). tools/make_installer.ps1 does the whole build.
#
# Everything here installs as the "app" component, and CPack packages only that, so Bare's and SDL's
# own install rules (headers, static libraries) stay out of the installer.

install(TARGETS Conqueror RUNTIME DESTINATION . COMPONENT app)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE DESTINATION . RENAME LICENSE.txt COMPONENT app)

# The Visual C++ runtime the .exe imports, next to it (a clean Windows has the UCRT, not this).
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
    include(InstallRequiredSystemLibraries)
    set(splorer_runtime "")
    foreach(lib IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        get_filename_component(name ${lib} NAME)
        if(name STREQUAL "vcruntime140.dll")
            list(APPEND splorer_runtime ${lib})
        endif()
    endforeach()
    if(NOT splorer_runtime)
        message(WARNING "vcruntime140.dll wasn't found: the installer will need the Visual C++ runtime installed")
    endif()
    install(PROGRAMS ${splorer_runtime} DESTINATION . COMPONENT app)
endif()

# Notices for what's built into the .exe: Bare, SDL3, stb, and the Inter and JetBrains Mono fonts.
FetchContent_GetProperties(sdl3)
FetchContent_GetProperties(stb)
set(splorer_notices
    "${BARE_DIR}/LICENSE|Bare.txt"
    "${sdl3_SOURCE_DIR}/LICENSE.txt|SDL3.txt"
    "${stb_SOURCE_DIR}/LICENSE|stb.txt"
    "${BARE_DIR}/assets/fonts/OFL.txt|Inter (OFL).txt"
    "${BARE_DIR}/assets/fonts/OFL-JetBrainsMono.txt|JetBrains Mono (OFL).txt")
foreach(entry IN LISTS splorer_notices)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 from)
    list(GET parts 1 as)
    if(EXISTS "${from}")
        install(FILES "${from}" DESTINATION licenses RENAME "${as}" COMPONENT app)
    else()
        message(WARNING "License notice not found, so the installer lacks it: ${from}")
    endif()
endforeach()

# ripgrep for searching inside files (splorer_rg, set in CMakeLists.txt: the fetched release or SPLORER_RG_EXE).
# Its license files must be next to it (they are in ripgrep's release zip).
if(splorer_rg)
    get_filename_component(rg_dir "${splorer_rg}" DIRECTORY)
    set(rg_licenses "")
    foreach(name COPYING LICENSE-MIT UNLICENSE)
        if(EXISTS "${rg_dir}/${name}")
            list(APPEND rg_licenses "${rg_dir}/${name}")
        endif()
    endforeach()
    if(NOT rg_licenses)
        message(FATAL_ERROR "ripgrep's license files (COPYING, LICENSE-MIT, UNLICENSE) aren't next to "
                            "${splorer_rg}. Use the folder from ripgrep's release zip.")
    endif()
    install(PROGRAMS "${splorer_rg}" DESTINATION . COMPONENT app)
    install(FILES ${rg_licenses} DESTINATION licenses/ripgrep COMPONENT app)
endif()

# 7-Zip (splorer_7z_dll, set in CMakeLists.txt): 7z.dll next to Conqueror.exe, unchanged, with the license files
# from the source package's DOC folder.
if(splorer_7z_dll)
    install(FILES "${splorer_7z_dll}" DESTINATION . COMPONENT app)
    install(TARGETS ConquerorArc RUNTIME DESTINATION . COMPONENT app)   # the archive worker (src/arc/worker.c)
    foreach(name License.txt copying.txt unRarLicense.txt readme.txt)
        install(FILES "${sevenzip_SOURCE_DIR}/DOC/${name}" DESTINATION licenses/7-zip COMPONENT app)
    endforeach()
endif()

# The VLC helper always; LibVLC (LGPL 2.1) only when SPLORER_VLC_RUNTIME names one to ship. Its plugins are
# installed unchanged, with VLC's license next to them and plugins.dat made at build time.
install(TARGETS ConquerorVLC RUNTIME DESTINATION . COMPONENT app)
if(SPLORER_VLC_RUNTIME)
    install(DIRECTORY ${CMAKE_BINARY_DIR}/bin/vlc/ DESTINATION vlc COMPONENT app)
endif()

# Conqueror Player (src/play) with libmpv (GPL-2.0-or-later), when SPLORER_LIBMPV_DIR has one. Staged in a
# player folder that the wizard's "Conqueror Player" option (on by default) installs next to Conqueror.exe;
# without it, Play uses mpv or VLC if there's one, else Windows' default player (ui_getplayer.c).
if(EXISTS "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
    install(TARGETS ConquerorPlayer RUNTIME DESTINATION player COMPONENT app)
    install(FILES "${SPLORER_LIBMPV_DIR}/libmpv-2.dll" DESTINATION player COMPONENT app)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/LICENSE.GPL ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/Copyright
                  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/SOURCE.txt
            DESTINATION player/licenses/mpv COMPONENT app)
    set(splorer_nsis_player "!define SPLORER_PLAYER
")
else()
    message(STATUS "No libmpv-2.dll in SPLORER_LIBMPV_DIR: the installer has no Conqueror Player")
    set(splorer_nsis_player "")
endif()

# The wizard's pictures, drawn from the app icon (needs Python with Pillow; else NSIS's own).
# NSIS's File doesn't find paths with forward slashes, and CPack copies these strings into
# CPackConfig.cmake unescaped: so native paths, with the backslashes doubled, in single quotes.
function(splorer_nsis_define name path)
    file(TO_NATIVE_PATH "${path}" native)
    string(REPLACE "\\" "\\\\" native "${native}")
    set(splorer_nsis_defines "${splorer_nsis_defines}!define ${name} '${native}'\n" PARENT_SCOPE)
endfunction()
set(splorer_nsis_defines "")
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico)
    splorer_nsis_define(SPLORER_ICON ${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/make_installer_art.py
                                ${CMAKE_BINARY_DIR}/installer
                        RESULT_VARIABLE art_result OUTPUT_QUIET ERROR_QUIET)
        if(art_result EQUAL 0)
            splorer_nsis_define(SPLORER_WELCOME_BMP ${CMAKE_BINARY_DIR}/installer/welcome.bmp)
            splorer_nsis_define(SPLORER_HEADER_BMP ${CMAKE_BINARY_DIR}/installer/header.bmp)
        else()
            message(STATUS "Installer pictures not made (tools/make_installer_art.py needs Pillow)")
        endif()
    endif()
endif()

set(CPACK_GENERATOR NSIS)
set(CPACK_PACKAGE_NAME Conqueror)
set(CPACK_PACKAGE_VENDOR Conqueror)
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "A fast file manager for Windows")
set(CPACK_PACKAGE_INSTALL_DIRECTORY Conqueror)
set(CPACK_PACKAGE_FILE_NAME "Conqueror-${PROJECT_VERSION}-setup")
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};Conqueror;app;/")
set(CPACK_NSIS_COMPRESSOR "/SOLID lzma")
set(CPACK_NSIS_DEFINES "${splorer_nsis_defines}${splorer_nsis_player}")
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)   # our NSIS.template.in
include(CPack)
