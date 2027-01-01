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

# Notices for what's built into the .exe: Bare, SDL3, stb, libyaml, Lua, and the Inter and JetBrains Mono fonts.
FetchContent_GetProperties(sdl3)
FetchContent_GetProperties(stb)
set(splorer_notices
    "${BARE_DIR}/LICENSE|Bare.txt"
    "${sdl3_SOURCE_DIR}/LICENSE.txt|SDL3.txt"
    "${stb_SOURCE_DIR}/LICENSE|stb.txt"
    "${libyaml_SOURCE_DIR}/License|libyaml.txt"
    "${CMAKE_BINARY_DIR}/notices/lua.txt|Lua.txt"
    "${CMAKE_SOURCE_DIR}/res/licenses/visualizer-ball.txt|visualizer-ball.txt"
    "${BARE_DIR}/assets/fonts/OFL.txt|Inter (OFL).txt"
    "${BARE_DIR}/assets/fonts/OFL-JetBrainsMono.txt|JetBrains Mono (OFL).txt")
list(APPEND splorer_notices ${conq_editor_notices})   # tree-sitter, its grammars and PCRE2 (cmake/editor.cmake)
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

# ffmpeg for the video editor (splorer_ffmpeg_dir, set in cmake/vedit.cmake: the fetched LGPL build or
# SPLORER_FFMPEG_DIR). Setup has no ffmpeg: Conqueror downloads it (src/mediaget.h). The portable ZIP gets ffmpeg.exe,
# ffprobe.exe and their DLLs in the folder ffmpeg (media-files.txt, tools/make_portable.ps1). The license file of the zip
# (LGPL 3), the GPL 3 text that the LGPL 3 refers to and SOURCE.txt (where the source is) go to licenses/ffmpeg.
# NOTICES.md and the notices folder (the license notices of the libraries in the bundled build, see
# docs/plans/m13-export.md, section 2.9) also go to licenses/ffmpeg. ffplay.exe is not installed.
set(conqueror_media_files "")
if(splorer_ffmpeg_dir)
    foreach(file ${splorer_ffmpeg_files})
        string(APPEND conqueror_media_files "ffmpeg|${file}\n")
    endforeach()
    install(FILES "${splorer_ffmpeg_dir}/LICENSE.txt" ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/COPYING.GPLv3
                  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/SOURCE.txt
                  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/NOTICES.md
            DESTINATION licenses/ffmpeg COMPONENT app)
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/notices
            DESTINATION licenses/ffmpeg COMPONENT app FILES_MATCHING PATTERN "*.txt")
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
install(TARGETS ConquerorOpen RUNTIME DESTINATION . COMPONENT app)
install(TARGETS ConquerorDialog LIBRARY DESTINATION . COMPONENT app)   # the file dialogs of other apps (dialogs.cmake)
if(TARGET ConquerorDialog32)
    install(FILES "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<$<BOOL:${CMAKE_CONFIGURATION_TYPES}>:$<CONFIG>/>ConquerorDialog32-${CONQUEROR_RELEASE}.dll"
            DESTINATION . COMPONENT app)
endif()
install(TARGETS ConquerorAdmin RUNTIME DESTINATION . COMPONENT app)   # the elevated helper (admin_helper.c)
if(TARGET Ravager)   # the cleaner program of the Clean screen (cmake/ravager.cmake)
    install(PROGRAMS "${ravager_built}" DESTINATION . COMPONENT app)
    if(EXISTS "${SPLORER_RAVAGER_DIR}/LICENSE")
        install(FILES "${SPLORER_RAVAGER_DIR}/LICENSE" DESTINATION licenses RENAME "Ravager.txt" COMPONENT app)
    else()
        message(WARNING "License not found, so the installer lacks it: ${SPLORER_RAVAGER_DIR}/LICENSE")
    endif()
    if(EXISTS "${SPLORER_RAVAGER_DIR}/NOTICE.md")
        install(FILES "${SPLORER_RAVAGER_DIR}/NOTICE.md" DESTINATION licenses RENAME "Ravager NOTICE.txt" COMPONENT app)
    endif()
    # The license texts of the Go modules that are linked into ravager.exe, in licenses/ravager/<module>. Go
    # lists the modules of the program (not the test modules) from ..\Ravager\go.sum, and gives the folder of
    # each in its module cache. A missing text gives a warning, as for the other notices.
    if(GO_EXECUTABLE AND EXISTS "${SPLORER_RAVAGER_DIR}/go.mod")
        execute_process(
            COMMAND "${GO_EXECUTABLE}" list -mod=readonly -deps
                    -f "{{with .Module}}{{if not .Main}}{{.Path}}|{{.Dir}}{{end}}{{end}}" ./cmd/ravager
            WORKING_DIRECTORY "${SPLORER_RAVAGER_DIR}"
            OUTPUT_VARIABLE ravager_modules OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE ravager_list_rc ERROR_QUIET)
        if(NOT ravager_list_rc EQUAL 0)
            message(WARNING "go list failed, so the installer lacks the license texts of the Go modules of ravager.exe")
            set(ravager_modules "")
        endif()
        string(REPLACE "\n" ";" ravager_modules "${ravager_modules}")
        list(REMOVE_DUPLICATES ravager_modules)
        foreach(entry IN LISTS ravager_modules)
            string(REPLACE "|" ";" parts "${entry}")
            list(GET parts 0 mod_path)
            list(GET parts 1 mod_dir)
            file(TO_CMAKE_PATH "${mod_dir}" mod_dir)
            file(GLOB mod_texts "${mod_dir}/LICENSE*" "${mod_dir}/COPYING*" "${mod_dir}/NOTICE*")
            if(mod_texts)
                string(REPLACE "/" "_" mod_folder "${mod_path}")
                install(FILES ${mod_texts} DESTINATION "licenses/ravager/${mod_folder}" COMPONENT app)
            else()
                message(WARNING "License text not found, so the installer lacks it: ${mod_path} (${mod_dir})")
            endif()
        endforeach()
    else()
        message(WARNING "Go was not found, so the installer lacks the license texts of the Go modules of ravager.exe")
    endif()
endif()
if(TARGET DiskEngines AND CONQUEROR_DISK_WRITES)   # the engines of the disk manager (cmake/disks.cmake)
    install(PROGRAMS ${disks_built} DESTINATION . COMPONENT app)
    install(FILES "${disks_src}/LICENSE-MIT" "${disks_src}/LICENSE-APACHE" DESTINATION licenses/disk-manage COMPONENT app)
    install(FILES "${disks_notices}" DESTINATION licenses RENAME "Rust crates (disk-manage).txt" COMPONENT app)
endif()
if(TARGET DiskReader)   # the disk reader of the Disks view (cmake/disk_reader.cmake)
    install(PROGRAMS "${reader_own}/ConquerorDisk.exe" DESTINATION . COMPONENT app)
    if(CONQUEROR_DISK_WRITES)
        install(PROGRAMS "${reader_own}/ConquerorDiskWrite.exe" DESTINATION . COMPONENT app)
    endif()
    install(FILES "${reader_notices}" DESTINATION licenses RENAME "Rust crates (ConquerorDisk).txt" COMPONENT app)
endif()
if(SPLORER_VLC_RUNTIME)
    install(DIRECTORY ${CMAKE_BINARY_DIR}/bin/vlc/ DESTINATION vlc COMPONENT app)
endif()

# Conqueror Player (src/play). Setup has no libmpv (GPL-2.0-or-later): Conqueror downloads it. The portable ZIP gets it from
# SPLORER_LIBMPV_DIR (media-files.txt). Staged in a player folder that the wizard's "Conqueror Player" option (on by default) installs next to Conqueror.exe;
# without it, Play uses mpv or VLC if there's one, else Windows' default player (ui_getplayer.c).
install(TARGETS ConquerorPlayer RUNTIME DESTINATION player COMPONENT app)
if(conqueror_vis_pictures)
    install(FILES ${conqueror_vis_pictures} DESTINATION player/visualizer COMPONENT app)
endif()
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/LICENSE.GPL ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/Copyright
                  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/SOURCE.txt
            DESTINATION player/licenses/mpv COMPONENT app)
set(splorer_nsis_player "!define SPLORER_PLAYER
!define MEDIA_MB_FFMPEG ${MEDIA_MB_ffmpeg}
!define MEDIA_MB_MPV ${MEDIA_MB_mpv}
")
if(EXISTS "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
    string(APPEND conqueror_media_files "mpv|${SPLORER_LIBMPV_DIR}/libmpv-2.dll\n")
else()
    message(STATUS "No libmpv-2.dll in SPLORER_LIBMPV_DIR: the portable ZIP can't play videos")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/media-files.txt" "${conqueror_media_files}")

# goz (MIT, https://github.com/mustafaahci/goz), the NTFS index service: the wizard's "Fast search service (goz)"
# option, off by default, runs "gozd install" with an administrator prompt (cmake/NSIS.template.in). The release
# zip is checked against its SHA-256 and kept in SPLORER_DEPS_CACHE, so a new build folder downloads nothing.
option(SPLORER_GOZ "Offer goz's search service in the installer" ON)
set(splorer_nsis_goz "")
if(SPLORER_GOZ)
    set(SPLORER_DEPS_CACHE "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Shared download and build cache")
    set(goz_version 0.7.2)
    set(goz_dir "${SPLORER_DEPS_CACHE}/goz-${goz_version}")
    if(NOT EXISTS "${goz_dir}/gozd.exe")
        set(goz_zip "${SPLORER_DEPS_CACHE}/goz-v${goz_version}-windows-x86_64.zip")
        file(DOWNLOAD "https://github.com/mustafaahci/goz/releases/download/v${goz_version}/goz-v${goz_version}-windows-x86_64.zip"
             "${goz_zip}" EXPECTED_HASH SHA256=fa48e6d3e0e23e077c22e68d6ee2f260783ff544b46c73e359302f07b458516a
             STATUS goz_status)
        list(GET goz_status 0 goz_code)
        if(goz_code EQUAL 0)
            file(ARCHIVE_EXTRACT INPUT "${goz_zip}" DESTINATION "${goz_dir}")
        else()
            message(WARNING "goz: the download failed (${goz_status}), so the installer has no goz option")
        endif()
    endif()
    if(EXISTS "${goz_dir}/gozd.exe")
        install(PROGRAMS "${goz_dir}/gozd.exe" DESTINATION goz COMPONENT app)
        install(FILES "${goz_dir}/LICENSE" DESTINATION goz COMPONENT app)
        set(splorer_nsis_goz "!define SPLORER_GOZ
")
    endif()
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

# Code signing, opt-in: SPLORER_SIGN_SHA1 is the thumbprint of a code-signing certificate in the Windows
# certificate store, so no password goes on a command line. CPack signs Conqueror's own programs after it stages
# them (cmake/sign_staged.cmake); NSIS signs the setup and its uninstaller when it writes them. Programs from
# others (rg.exe, 7z.dll, libmpv, LibVLC, the Visual C++ runtime) keep their own signatures.
set(SPLORER_SIGN_SHA1 "" CACHE STRING "Thumbprint of a code-signing certificate in the certificate store; empty: no signing")
set(SPLORER_SIGN_TIMESTAMP "http://timestamp.digicert.com" CACHE STRING "RFC 3161 time-stamp server used when signing")
if(SPLORER_SIGN_SHA1)
    if(NOT SPLORER_SIGN_SHA1 MATCHES "^[0-9A-Fa-f]+$" OR NOT SPLORER_SIGN_TIMESTAMP MATCHES "^https?://[^ \"']+$")
        message(FATAL_ERROR "SPLORER_SIGN_SHA1 must be a thumbprint (hex digits) and SPLORER_SIGN_TIMESTAMP a URL")
    endif()
    file(GLOB splorer_signtools "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/signtool.exe")
    list(SORT splorer_signtools COMPARE NATURAL ORDER DESCENDING)   # the newest Windows SDK first
    set(splorer_signtool_dir "")
    if(splorer_signtools)
        list(GET splorer_signtools 0 splorer_signtool)
        get_filename_component(splorer_signtool_dir "${splorer_signtool}" DIRECTORY)
    endif()
    find_program(SPLORER_SIGNTOOL signtool HINTS "${splorer_signtool_dir}" DOC "signtool.exe from the Windows SDK")
    if(NOT SPLORER_SIGNTOOL)
        message(FATAL_ERROR "SPLORER_SIGN_SHA1 is set, but signtool.exe wasn't found. Install the Windows SDK.")
    endif()
    set(CPACK_SPLORER_SIGNTOOL "${SPLORER_SIGNTOOL}")
    set(CPACK_SPLORER_SIGN_SHA1 "${SPLORER_SIGN_SHA1}")
    set(CPACK_SPLORER_SIGN_TIMESTAMP "${SPLORER_SIGN_TIMESTAMP}")
    set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sign_staged.cmake")
    splorer_nsis_define(SPLORER_SIGNTOOL "${SPLORER_SIGNTOOL}")
    set(splorer_nsis_defines "${splorer_nsis_defines}!define SPLORER_SIGN_SHA1 ${SPLORER_SIGN_SHA1}\n")
    set(splorer_nsis_defines "${splorer_nsis_defines}!define SPLORER_SIGN_TIMESTAMP ${SPLORER_SIGN_TIMESTAMP}\n")
    message(STATUS "The installer and Conqueror's programs are signed with certificate ${SPLORER_SIGN_SHA1}")
endif()

# All programs that the installer ships. The Conqueror target does not build ConquerorRemote.exe (cargo) and
# ravager.exe (go), so tools/make_installer.ps1 builds this target: else a new build folder has no ravager.exe, and
# the installer can get an old ConquerorRemote.exe from remote/target.
add_custom_target(installer_files)
foreach(program Conqueror ConquerorRemote Ravager)
    if(TARGET ${program})
        add_dependencies(installer_files ${program})
    endif()
endforeach()

set(CPACK_GENERATOR NSIS)
set(CPACK_PACKAGE_NAME Conqueror)
set(CPACK_PACKAGE_VENDOR Conqueror)
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_CONQUEROR_RELEASE ${CONQUEROR_RELEASE})   # the version that a person reads, with "-beta" for a test release
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "A fast file manager for Windows")
set(CPACK_CONQUEROR_COPYRIGHT "${CONQUEROR_COPYRIGHT}")   # for the version data of the setup program
set(CPACK_PACKAGE_INSTALL_DIRECTORY Conqueror)
set(CPACK_PACKAGE_FILE_NAME "Conqueror-${CONQUEROR_RELEASE}-setup")
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};Conqueror;app;/")
set(CPACK_NSIS_COMPRESSOR "/SOLID lzma")
set(CPACK_NSIS_DEFINES "${splorer_nsis_defines}${splorer_nsis_player}${splorer_nsis_goz}${conqueror_nsis_remote}")
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)   # our NSIS.template.in
include(CPack)
