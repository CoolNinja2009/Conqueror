cmake_minimum_required(VERSION 3.24)
project(Conqueror VERSION 1.1.2 LANGUAGES C)

# A test release before <version> has a label: "beta", "rc.2". The setup program, `--version` and the dialog DLL then have the name
# <version>-<label>. The DLL needs it: an app can have the DLL of the beta loaded while the final version installs its own.
set(CONQUEROR_PRERELEASE "" CACHE STRING "Label of a test release: alpha, beta or rc, with an optional number (beta.2). Empty: none")
set(CONQUEROR_RELEASE "${PROJECT_VERSION}")
if(CONQUEROR_PRERELEASE)
    if(NOT CONQUEROR_PRERELEASE MATCHES "^(alpha|beta|rc)(\\.[1-9][0-9]*)?$")
        message(FATAL_ERROR "CONQUEROR_PRERELEASE: ${CONQUEROR_PRERELEASE} is not a label such as beta or rc.2")
    endif()
    string(APPEND CONQUEROR_RELEASE "-${CONQUEROR_PRERELEASE}")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    include(cmake/macos.cmake)
    return()
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Conqueror builds for Windows, Linux and macOS")
endif()

# The developer tools: ConquerorContext.exe and the sample data of the network sheets (for captures). The installer
# build sets this to OFF (tools/make_installer.ps1). The build folder keeps the last value.
set(CONQUEROR_UPDATE_REPO "CoolNinja2009/Conqueror" CACHE STRING "GitHub repository with the releases for updates (owner/name). It must be public. Empty: no updates")
option(CONQUEROR_DEV_TOOLS "Build the developer tools and the sample data for captures (OFF for the installer)" ON)
# OFF: the Disks view only looks (src/disks_release.h), and the installer has no program that writes to a disk.
option(CONQUEROR_DISK_WRITES "Conqueror can change disks: partitions, clones, erases and start sticks" ON)

# The version data of a program: its Properties sheet and its row in Task Manager. src/version.rc.in is the template.
set(CONQUEROR_COPYRIGHT "Copyright (C) 2026 CoolN. Licensed under AGPL-3.0-or-later.")
function(conqueror_version_info target description)
    if(NOT WIN32)
        return()        # Linux programs have no version data
    endif()
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in ${CMAKE_BINARY_DIR}/version/${target}.rc @ONLY)
    target_sources(${target} PRIVATE ${CMAKE_BINARY_DIR}/version/${target}.rc)
endfunction()

# Bare lives next to this repository by default (../Bare).
set(BARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Bare" CACHE PATH "Path to the Bare framework")
if(NOT WIN32)
    include(cmake/linux_flags.cmake)      # before Bare: the flags are for all code
endif()
include(cmake/source_paths.cmake)         # before Bare too: no program holds a folder of this computer
set(BARE_BUILD_CLI ${CONQUEROR_DEV_TOOLS})    # bare: runs Conqueror hidden for a test (docs/notes/testing.md)
set(BARE_TESTABLE ${CONQUEROR_DEV_TOOLS})     # a released program has no test driver
add_subdirectory(${BARE_DIR} bare)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    set(SPLORER_WARNINGS /W4 /utf-8 /we4013)   # C4013: a call to an undeclared function is an error
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    set(SPLORER_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wno-missing-field-initializers
        -Wno-format-truncation   # display strings are cut on purpose (snprintf into fixed buffers)
        -Werror=implicit-function-declaration)
endif()
if(WIN32)
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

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
    SQLITE_USE_ALLOCA $<$<BOOL:${WIN32}>:SQLITE_WIN32_MALLOC>)
if(MSVC)
    target_compile_options(sqlite3 PRIVATE /W0 /utf-8)
else()
    target_compile_options(sqlite3 PRIVATE -w)
endif()

# The code editor's third parties (tree-sitter, its grammars, PCRE2) and the editor core library conq_editor.
include(cmake/editor.cmake)

# libyaml 0.2.5 (MIT) reads the rules files. CMake fetches the official release and checks it against the SHA-256
# that packagers publish. SOURCE_SUBDIR names a folder that is not in the archive, so libyaml's own CMakeLists.txt
# (tests, install rules) does not run. We build only the event parser: no loader, emitter, dumper or writer.
# To update: take the new release from https://github.com/yaml/libyaml/releases, compare its SHA-256 with a
# published value, and keep the version here and in THIRD_PARTIES.md in step.
FetchContent_Declare(libyaml
    URL https://github.com/yaml/libyaml/releases/download/0.2.5/yaml-0.2.5.tar.gz
    URL_HASH SHA256=c642ae9b75fee120b2d96c712538bd2cf283228d2337df2cf2988e3c02678ef4
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    SOURCE_SUBDIR no-cmake-build)
FetchContent_MakeAvailable(libyaml)
add_library(yaml STATIC
    ${libyaml_SOURCE_DIR}/src/api.c
    ${libyaml_SOURCE_DIR}/src/reader.c
    ${libyaml_SOURCE_DIR}/src/scanner.c
    ${libyaml_SOURCE_DIR}/src/parser.c)
target_include_directories(yaml SYSTEM PUBLIC ${libyaml_SOURCE_DIR}/include)
target_compile_definitions(yaml PUBLIC YAML_DECLARE_STATIC)
target_compile_definitions(yaml PRIVATE
    YAML_VERSION_MAJOR=0 YAML_VERSION_MINOR=2 YAML_VERSION_PATCH=5 YAML_VERSION_STRING="0.2.5")
if(MSVC)
    target_compile_options(yaml PRIVATE /W0 /utf-8)
else()
    target_compile_options(yaml PRIVATE -w)
endif()

# Lua 5.4.9 (MIT) runs the scripts of rules. CMake fetches the official release and checks it against the SHA-256
# on https://www.lua.org/ftp/. SOURCE_SUBDIR names a folder that is not in the archive. We build the core, lauxlib
# and the base, coroutine, math, string, table and utf8 libraries only. lua.c, luac.c, linit.c and the io, os,
# package and debug libraries (liolib.c, loslib.c, loadlib.c, ldblib.c) are not in the program.
# To update: take the newest 5.4.x from https://www.lua.org/ftp/, compare its SHA-256 with the value on that page,
# and keep the version here and in THIRD_PARTIES.md in step.
FetchContent_Declare(lua
    URL https://www.lua.org/ftp/lua-5.4.9.tar.gz
    URL_HASH SHA256=2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    SOURCE_SUBDIR no-cmake-build)
FetchContent_MakeAvailable(lua)
set(lua_src ${lua_SOURCE_DIR}/src)
add_library(lua54 STATIC
    ${lua_src}/lapi.c ${lua_src}/lcode.c ${lua_src}/lctype.c ${lua_src}/ldebug.c ${lua_src}/ldo.c
    ${lua_src}/ldump.c ${lua_src}/lfunc.c ${lua_src}/lgc.c ${lua_src}/llex.c ${lua_src}/lmem.c
    ${lua_src}/lobject.c ${lua_src}/lopcodes.c ${lua_src}/lparser.c ${lua_src}/lstate.c ${lua_src}/lstring.c
    ${lua_src}/ltable.c ${lua_src}/ltm.c ${lua_src}/lundump.c ${lua_src}/lvm.c ${lua_src}/lzio.c
    ${lua_src}/lauxlib.c ${lua_src}/lbaselib.c ${lua_src}/lcorolib.c ${lua_src}/lmathlib.c ${lua_src}/lstrlib.c
    ${lua_src}/ltablib.c ${lua_src}/lutf8lib.c)
target_include_directories(lua54 SYSTEM PUBLIC ${lua_src})
if(MSVC)
    target_compile_options(lua54 PRIVATE /W0 /utf-8)
else()
    target_compile_options(lua54 PRIVATE -w)
endif()
# The archive has no license file. The MIT notice is the comment at the end of lua.h: write it to
# notices/lua.txt for the installer (cmake/packaging.cmake), without the "* " at the start of each line.
file(READ ${lua_src}/lua.h lua_header)
string(REPLACE "\r" "" lua_header "${lua_header}")
string(REGEX MATCH "Copyright \\(C\\) [^\n]*Lua\\.org, PUC-Rio\\.(\n\\*( [^\n]*)?)*" lua_notice "${lua_header}")
if(NOT lua_notice MATCHES "Permission is hereby granted")
    message(FATAL_ERROR "The MIT notice at the end of ${lua_src}/lua.h was not found.")
endif()
string(REGEX REPLACE "\n\\* ?" "\n" lua_notice "${lua_notice}")
string(STRIP "${lua_notice}" lua_notice)
file(WRITE ${CMAKE_BINARY_DIR}/notices/lua.txt "${lua_notice}\n")

# The platform layer (src/plat/): every Win32, COM and Shell call of Conqueror, behind small C interfaces. Each
# subsystem adds its Windows file to src/plat/win/; the glob takes it in. tools/check_plat.cmake fails the build
# when a file outside src/plat/ includes a Windows header.
if(WIN32)
    file(GLOB conqueror_plat_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/plat/win/*.c)
else()
    file(GLOB conqueror_plat_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/plat/posix/*.c
         ${CMAKE_CURRENT_SOURCE_DIR}/src/plat/linux/*.c)
endif()
add_library(conqueror_plat STATIC ${conqueror_plat_sources})
target_include_directories(conqueror_plat PUBLIC src/plat)
target_compile_options(conqueror_plat PRIVATE ${SPLORER_WARNINGS})
# For all code of Conqueror. Without it, a program reads none of the variables that put a test program or a test file in the
# place of the disk engine.
if(CONQUEROR_DEV_TOOLS)
    target_compile_definitions(conqueror_plat PUBLIC CONQUEROR_DEV_TOOLS=1)
endif()
if(NOT CONQUEROR_DISK_WRITES)
    target_compile_definitions(conqueror_plat PUBLIC CONQUEROR_DISKS_LOOK_ONLY=1)
endif()
if(WIN32)
    set_source_files_properties(src/plat/win/dialogs.c PROPERTIES COMPILE_DEFINITIONS "CONQUEROR_VERSION_W=L\"${CONQUEROR_RELEASE}\"")
endif()
if(WIN32)
    target_link_libraries(conqueror_plat PUBLIC shlwapi shell32 ole32 oleaut32 uuid advapi32 bcrypt windowscodecs gdi32
        user32 comctl32 uxtheme dwmapi propsys cldapi)
    target_link_libraries(conqueror_plat PUBLIC cfgmgr32 wbemuuid)   # the reads of the disk manager (win/disks.c)
    target_link_libraries(conqueror_plat PUBLIC virtdisk netapi32)   # who uses a volume (win/disks_users.c)
    target_link_libraries(conqueror_plat PUBLIC wofutil taskschd)   # the care of disks without rights (win/pack.c, win/care.c)
else()
    include(cmake/linux_plat.cmake)       # the libraries of the platform layer
endif()

# The fake of plat_disks_session for test_disks_job, while the platform layer of this system has none.
function(conqueror_disks_fake target fake)
    if(WIN32)
        file(GLOB sources src/plat/win/*.c)
    else()
        file(GLOB sources src/plat/linux/*.c src/plat/posix/*.c)
    endif()
    foreach(f ${sources})
        file(STRINGS ${f} found REGEX "^PlatDiskSession *\\* *plat_disks_session")
        if(found)
            return()
        endif()
    endforeach()
    target_sources(${target} PRIVATE ${fake})
    target_compile_definitions(${target} PRIVATE DISKS_FAKE)
endfunction()

# Everything below the UI: filesystem, shell, address bar. No Bare, so the
# headless tests link it without a window.
add_library(splorer_core STATIC
    src/util.c
    src/cmd.c
    src/fs.c
    src/rgline.c
    src/docsearch.c
    src/doccache.c
    src/query.c
    src/addr.c
    src/cliargs.c
    src/catalog.c
    src/nameindex.c
    src/ops.c
    src/fastcopy.c
    src/fastdelete.c
    src/fastbin.c
    src/xferstat.c
    src/dlopts.c
    src/rename.c
    src/arcpath.c
    src/arctools.c
    src/arc.c
    src/arcview.c
    src/arc/journal.c
    src/dirsize.c
    src/storehist.c
    src/storescan.c
    src/side_tree.c
    src/sizes.c
    src/clip.c
    src/clipboard_files.c
    src/db.c
    src/goz.c
    src/remote.c
    src/rpath.c
    src/remoteview.c
    src/watch.c
    src/recheck.c
    src/explorerkeep.c
    src/update.c
    src/mediatools.c
    src/libname.c
    src/libgroup.c
    src/library.c
    src/tags.c
    src/media.c
    src/photo.c
    src/jpeghead.c
    src/cols.c
    src/profiles.c
    src/sidebar.c
    src/setfind.c
    src/viewrule.c
    src/panes.c
    src/posters.c
    src/pics.c
    src/player.c
    src/play/mpvlib.c
    src/openwith.c
    src/rules.c
    src/rules_engine.c
    src/script.c
    src/compare.c
    src/dupes.c
    src/diskmap.c
    src/treecache.c
    src/quick.c
    src/hashes.c
    src/persona.c
    src/persona_scan.c
    src/term.c
    src/git.c
    src/gitlog.c
    src/gitedit.c
    src/repos.c
    src/clean.c
    src/winclean.c src/winclean_run.c src/pcapps.c
    src/cleanmap.c
    src/games.c
    src/games_scan.c src/games_play.c src/games_online.c
    src/pickmsg.c
    src/nexus_art.c
    src/theme.c
    src/cardfacts.c
    src/facts.c
    src/recover.c
    src/workspace.c
    src/plugins.c
    src/portable.c
    src/elevate.c
    src/instant.c
    src/disks.c
    src/disks_job.c
    src/disks_queue.c
    src/disks_sess.c
    src/copy_jobs.c
    src/disk_images.c
    src/disk_trial.c
    src/disk_write.c
    src/disk_multi.c
    src/disk_found.c
    src/pc_start.c
    src/netboot_view.c
    src/disk_pools.c
    src/disk_newpc.c
    src/wipe.c
    src/disk_tasks.c
    src/shutjobs.c
    src/image_remote.c
    src/clone_trial.c
    src/disks_doc.c
    src/disks_read.c
    src/disks_hist.c
    src/seeds.c src/seedsrc.c src/seedfind.c src/seedserve.c src/seedpack.c src/seedview.c
)
target_include_directories(splorer_core PUBLIC src)
target_compile_options(splorer_core PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(splorer_core PUBLIC conqueror_plat sqlite3 yaml lua54)
include(cmake/zip.cmake)      # miniz, for seeds
target_link_libraries(splorer_core PRIVATE conqueror_zip)
# The JSON reader (src/json.c, in conq_covers of cmake/covers.cmake) reads the manifests of plugins (src/plugins.c).
target_link_libraries(splorer_core PUBLIC conq_covers)

set(conqueror_ui_sources
    src/main.c
    src/picker.c
    src/pickpipe.c
    src/ui_picker.c
    src/ui_pickboard.c
    src/look.c
    src/textfonts.c
    src/shell.c
    src/icons.c
    src/ui_icons.c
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
    src/ui_edges.c
    src/ui_tabdock.c
    src/ui_panes.c
    src/ui_nav.c
    src/ui_rename.c
    src/ui_arc.c
    src/ui_remote.c
    src/ui_net.c
    src/ui_home.c
    src/ui_continue.c
    src/ui_pics.c
    src/ui_library.c
    src/ui_context.c
    src/ui_palette.c
    src/ui_commands.c
    src/ui_cmdline.c
    src/ui_progline.c
    src/ui_history.c
    src/ui_settings.c
    src/ui_sizes.c
    src/ui_getplayer.c
    src/ui_openalways.c
    src/ui_download.c
    src/ui_tools.c
    src/ui_clean.c
    src/ui_clean_pc.c
    src/ui_games.c
    src/ui_disks.c
    src/ui_disks_health.c
    src/ui_disks_sample.c
    src/ui_copies.c
    src/ui_images.c
    src/ui_clone.c
    src/ui_disks_tools.c
    src/ui_disks_guide.c
    src/ui_disks_list.c
    src/ui_disks_care.c
    src/ui_disks_bitlocker.c
    src/ui_disks_spaces.c
    src/ui_disks_iscsi.c
    src/ui_disks_luks.c
    src/ui_disks_media.c
    src/ui_disks_multi.c
    src/ui_disks_fix.c
    src/ui_disks_recover.c
    src/ui_disks_wipe.c
    src/ui_disks_start.c
    src/ui_disks_netboot.c
    src/ui_disks_pools.c
    src/ui_disks_bootmenu.c
    src/ui_disks_newpc.c
    src/ui_disks_tasks.c
    src/ui_disks_off.c
    src/ui_disks_clonetrial.c
    src/ui_images_remote.c
    src/ui_disks_saved.c
    src/ui_disks_edit.c
    src/ui_disks_watch.c
    src/ui_seeds.c src/ui_seeds_sheet.c
    src/ui_tags.c
    src/ui_fm.c
    src/ui_instant.c
    src/ui_xfer_detail.c
    src/ui_quick.c
    src/ui_git.c
    src/ui_repos.c
    src/ui_profiles.c
    src/ui_setup.c
    src/ui_about.c
    src/ui_timeline.c
    src/ui_storage.c
    src/ui_storage_big.c
    src/ui_storage_draw.c
    src/ui_gitdiff.c
    src/ui_term.c
    src/ui_hashes.c
    src/ui_persona.c
    src/ui_details.c
    src/ui_safety.c
    src/ui_workspace.c
    src/ui_plugins.c
    src/ui_theme.c
    src/ui_nexus.c
    src/ui_rules.c
    src/ui_coder.c
    src/ui_coder_recover.c
    src/ui_coder_complete.c
    src/ui_coder_lsp.c
    src/ui_coder_fold.c
    src/ui_coder_format.c
    src/ui_coder_blame.c
    src/ui_coder_md.c
    src/ui_coder_lists.c
    src/ui_coder_saveas.c
    src/ui_coder_find.c
    src/ui_hex.c
    src/ui_bigtext.c
    src/play/thumbs.c
)
if(NOT WIN32)
    list(APPEND conqueror_ui_sources src/ui_props.c)      # Windows shows its own Properties and "Open with"
    include(cmake/linux.cmake)            # the programs and the tests of the Linux version
    return()
endif()
add_executable(Conqueror WIN32 ${conqueror_ui_sources} src/app.rc)
target_compile_definitions(Conqueror PRIVATE "CONQUEROR_VERSION=\"${CONQUEROR_RELEASE}\"" "CONQUEROR_UPDATE_REPO=\"${CONQUEROR_UPDATE_REPO}\"")
target_compile_options(Conqueror PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(Conqueror PRIVATE splorer_core bare conq_editor)
if(TARGET bare_cli)
    set_target_properties(bare_cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    add_dependencies(Conqueror bare_cli)
endif()
conqueror_version_info(Conqueror "Conqueror")

# Document previews run outside the file manager. PDFium is the build without V8 or XFA.
if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
    FetchContent_Declare(docpdf
        URL https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/8206/pdfium-win-x64.tgz
        URL_HASH SHA256=6b24b1d1247e2471ef90042546ec8500bffc3d6948b03c367bc148e87dd45489
        SOURCE_SUBDIR unused)
    FetchContent_Declare(doczip
        URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.0
        URL_HASH SHA256=09569fc19d060ac9f5999ba9356728c2494ebe6a24ac0eb0a6b6ae3d396cfea6
        SOURCE_SUBDIR unused)
    FetchContent_MakeAvailable(docpdf doczip)
    file(WRITE "${doczip_BINARY_DIR}/miniz_export.h" "#define MINIZ_EXPORT
")
    add_executable(ConquerorDoc src/doc_worker.c src/doc_text.c src/doc_pic.c src/doc_piclayers.c src/doc_picraw.c src/doc_pic3d.c src/json.c src/plat/win/apps/doc_pdf.c ${doczip_SOURCE_DIR}/miniz.c
        ${doczip_SOURCE_DIR}/miniz_zip.c ${doczip_SOURCE_DIR}/miniz_tinfl.c)
    conqueror_version_info(ConquerorDoc "Conqueror document preview")
    target_compile_definitions(ConquerorDoc PRIVATE MINIZ_NO_STDIO MINIZ_NO_DEFLATE_APIS)
    FetchContent_GetProperties(stb)
    target_include_directories(ConquerorDoc PRIVATE src ${docpdf_SOURCE_DIR}/include ${doczip_SOURCE_DIR} ${doczip_BINARY_DIR} ${stb_SOURCE_DIR})
    target_link_libraries(ConquerorDoc PRIVATE conqueror_plat "${docpdf_SOURCE_DIR}/lib/pdfium.dll.lib")
    add_custom_command(TARGET ConquerorDoc POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${docpdf_SOURCE_DIR}/bin/pdfium.dll" "$<TARGET_FILE_DIR:ConquerorDoc>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${docpdf_SOURCE_DIR}/licenses" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/pdfium"
        COMMAND ${CMAKE_COMMAND} -E copy "${docpdf_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/pdfium/LICENSE"
        COMMAND ${CMAKE_COMMAND} -E copy "${doczip_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/miniz.txt" VERBATIM)
    target_sources(Conqueror PRIVATE src/doc_preview.c)
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_DOC_PREVIEW)
    add_dependencies(Conqueror ConquerorDoc)
    install(TARGETS ConquerorDoc RUNTIME DESTINATION . COMPONENT app)
    install(FILES "${docpdf_SOURCE_DIR}/bin/pdfium.dll" DESTINATION . COMPONENT app)
    install(DIRECTORY "${docpdf_SOURCE_DIR}/licenses/" DESTINATION licenses/pdfium COMPONENT app)
    install(FILES "${docpdf_SOURCE_DIR}/LICENSE" DESTINATION licenses/pdfium COMPONENT app)
    install(FILES "${doczip_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME miniz.txt COMPONENT app)
endif()
# The shaders of the Git timeline strip (src/ui_timeline.c). Commit the generated header: a machine without glslc
# and shadercross uses it.
bare_add_shaders(Conqueror OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/timeline_shaders.h SOURCES
    src/shaders/timeline.glsl
    src/shaders/timeline_resolve.glsl
    src/shaders/storage.glsl
)
if(MSVC)
    target_link_options(Conqueror PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)   # app.rc carries ours
    # A start that a waiting process takes (src/plat/win/spare.c) needs none of these. They load at their first call.
    target_link_libraries(Conqueror PRIVATE delayimp)
    foreach(dll winmm imm32 version setupapi uiautomationcore d3d11 dxgi mfplat mfreadwrite shlwapi oleaut32 ole32 shell32 comctl32 dwmapi propsys
            cldapi cfgmgr32 virtdisk wofutil winhttp bcrypt gdi32)
        target_link_options(Conqueror PRIVATE /DELAYLOAD:${dll}.dll)
    endforeach()
    target_link_options(Conqueror PRIVATE /IGNORE:4199)   # a name of the list that this build does not use
else()
    target_link_options(Conqueror PRIVATE -mwindows)
endif()

# Conqueror Player (src/play): libmpv with controls drawn by Bare. It loads libmpv-2.dll at run time from the folder mpv next to
# itself, so it builds without it; SPLORER_LIBMPV_DIR (a folder with libmpv-2.dll, such as shinchiro's
# mpv-dev-x86_64 build) is copied to that folder, and the installer ships it.
add_executable(ConquerorPlayer WIN32 src/play/play.c src/play/ui.c src/play/mpvlib.c src/play/thumbs.c src/play/opts.c src/play/picture.c src/app.rc)
target_compile_options(ConquerorPlayer PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorPlayer PRIVATE conqueror_plat bare)
conqueror_version_info(ConquerorPlayer "Conqueror Player")
# The icon and the brand images are tracked, so each checkout builds the same program.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico")
    target_compile_definitions(Conqueror PRIVATE SPLORER_HAS_ICON)
    target_compile_definitions(ConquerorPlayer PRIVATE SPLORER_HAS_ICON)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror.ico")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png")
    target_compile_definitions(Conqueror PRIVATE SPLORER_HAS_BRAND)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand.png")
endif()
# The other app icons for Settings > Appearance > App icon (amber and teal). Only Conqueror gets them.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror-amber.ico" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror-teal.ico")
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_HAS_ICON_CHOICES)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror-amber.ico" "${CMAKE_CURRENT_SOURCE_DIR}/res/Conqueror-teal.ico")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-amber.png" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-teal.png")
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_HAS_BRAND_CHOICES)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-amber.png" "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-teal.png")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/icons.pack")
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_HAS_ICON_PACK)
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/icons.pack")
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
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ConquerorPlayer>/mpv
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPLORER_LIBMPV_DIR}/libmpv-2.dll" $<TARGET_FILE_DIR:ConquerorPlayer>/mpv/libmpv-2.dll
        VERBATIM)
endif()
# The visualiser of the player for audio-only files (src/play/vis_*.c) and its tests.
include(cmake/vis.cmake)
# Cover art from the internet for the player and the file list.
include(cmake/covers.cmake)
# Playlists and the other rules of the player.
include(cmake/play.cmake)
include(cmake/themes.cmake)
target_include_directories(Conqueror PRIVATE ${CMAKE_BINARY_DIR}/generated)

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

# 7-Zip 26.06 (LGPL 2.1 or later, with the unRAR restriction and BSD parts) for archives: 7z.dll, loaded only by
# the archive worker ConquerorArc.exe. CMake fetches the 7-Zip source package, checked against the SHA-256 in
# docs/notes/7zip.md, and builds the Format7zF bundle unchanged with 7-Zip's own nmake makefiles (the Visual Studio
# C++ tools give nmake and ml64). The first build takes some minutes. sevenzip_console (not in ALL) builds the
# console 7z.exe into tools/7z/ for tools/make_archive_fixture.ps1 only; it is never installed.
# SPLORER_ARCHIVES=OFF (the default with GCC) leaves the archive engine out: no fetch, and arc_start ends with
# "not available".
if(MSVC)
    set(sz_default ON)
else()
    set(sz_default OFF)
endif()
option(SPLORER_ARCHIVES "Build the 7-Zip archive engine" ${sz_default})
set(splorer_7z_dll "")
if(SPLORER_ARCHIVES)
    if(NOT MSVC)
        message(FATAL_ERROR "7-Zip: the archive engine builds with MSVC only. Use -DSPLORER_ARCHIVES=OFF.")
    endif()
    # One shared copy for all build folders: the source and nmake's output (x64 folders) stay in
    # SPLORER_DEPS_CACHE. A new build folder then downloads nothing and builds 7-Zip only if its x64 output is
    # missing. Remove the cache folder to start again from the download.
    set(SPLORER_DEPS_CACHE "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Shared download and build cache for 7-Zip")
    set(sz_cache "${SPLORER_DEPS_CACHE}/7zip-26.06")
    if(EXISTS "${sz_cache}/CPP/7zip/Archive/IArchive.h")
        set(FETCHCONTENT_SOURCE_DIR_SEVENZIP "${sz_cache}" CACHE PATH "7-Zip source (the shared cache)" FORCE)
    elseif(FETCHCONTENT_SOURCE_DIR_SEVENZIP STREQUAL sz_cache)
        unset(FETCHCONTENT_SOURCE_DIR_SEVENZIP CACHE)   # the cache folder was removed: download again
    endif()
    FetchContent_Declare(sevenzip
        SOURCE_DIR "${sz_cache}"
        URL https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.tar.xz
        URL_HASH SHA256=a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4
        DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(sevenzip)
    # nmake needs the MSVC environment: vcvars64.bat from the compiler's path
    # (VC/Tools/MSVC/<v>/bin/Hostx64/x64/cl.exe -> VC/Auxiliary/Build/vcvars64.bat).
    get_filename_component(sz_cl_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    get_filename_component(sz_vcvars "${sz_cl_dir}/../../../../../../Auxiliary/Build/vcvars64.bat" ABSOLUTE)
    if(NOT EXISTS "${sz_vcvars}")
        message(FATAL_ERROR "7-Zip: vcvars64.bat is not at ${sz_vcvars}. Build from a Visual Studio x64 setup, "
                            "or use -DSPLORER_ARCHIVES=OFF.")
    endif()
    file(TO_NATIVE_PATH "${sz_vcvars}" sz_vcvars_native)
    file(TO_NATIVE_PATH "${sevenzip_SOURCE_DIR}/CPP/7zip" sz_root_native)
    set(sz_script "${CMAKE_BINARY_DIR}/sevenzip_build.cmd")
    file(WRITE "${sz_script}" "@echo off\r\ncall \"${sz_vcvars_native}\" >nul || exit /b 1\r\n"
                              "cd /d \"${sz_root_native}\\%1\" || exit /b 1\r\n"
                              "nmake /nologo PLATFORM=x64 || exit /b 1\r\n")
    set(sz_dll_built "${sevenzip_SOURCE_DIR}/CPP/7zip/Bundles/Format7zF/x64/7z.dll")
    add_custom_command(OUTPUT "${sz_dll_built}"
        COMMAND cmd /c "${sz_script}" Bundles\\Format7zF
        COMMENT "Building 7z.dll (7-Zip 26.06, Format7zF)"
        VERBATIM)
    add_custom_target(sevenzip_dll ALL DEPENDS "${sz_dll_built}")
    add_custom_command(TARGET sevenzip_dll POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${sz_dll_built}" ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>
        VERBATIM)
    add_dependencies(Conqueror sevenzip_dll)
    set(splorer_7z_dll "${sz_dll_built}")
    set(sz_exe_built "${sevenzip_SOURCE_DIR}/CPP/7zip/UI/Console/x64/7z.exe")
    add_custom_command(OUTPUT "${sz_exe_built}"
        COMMAND cmd /c "${sz_script}" UI\\Console
        COMMENT "Building the console 7z.exe (7-Zip 26.06), for the fixture script only"
        VERBATIM)
    add_custom_target(sevenzip_console DEPENDS "${sz_exe_built}" "${sz_dll_built}")
    add_custom_command(TARGET sevenzip_console POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/tools/7z
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${sz_exe_built}" "${sz_dll_built}" ${CMAKE_BINARY_DIR}/tools/7z
        VERBATIM)
endif()

# The VLC playback helper (src/plat/win/apps/vlc_helper.c, a Windows program as a whole). It loads LibVLC 3 at run
# time, so it builds without VLC. It finds LibVLC in a vlc folder next to it, else in an installed VLC. To ship one:
# -DSPLORER_VLC_RUNTIME=<a VLC 3.0 folder, such as the one in vlc-3.0.x-win64.zip>. Its libvlc.dll, libvlccore.dll, plugins and license notice are
# copied to bin/vlc, and plugins.dat is made there with vlc-cache-gen.
add_executable(ConquerorVLC WIN32 src/plat/win/apps/vlc_helper.c)
target_compile_options(ConquerorVLC PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorVLC PRIVATE conqueror_plat)
conqueror_version_info(ConquerorVLC "Conqueror VLC helper")
if(NOT MSVC)
    target_link_options(ConquerorVLC PRIVATE -municode -mwindows)
endif()
add_dependencies(Conqueror ConquerorVLC)
# ConquerorOpen.exe: the default file manager helper (src/plat/win/apps/fm_helper.c, docs/plans/m14-default-fm.md):
# the launcher for folder opens, the registry changes and their undo, the Explorer watch, the tray icon and the
# dialog jump.
add_executable(ConquerorOpen WIN32 src/plat/win/apps/fm_helper.c src/plat/win/apps/dialog_catch.c src/json.c src/explorerkeep.c)
target_compile_options(ConquerorOpen PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorOpen PRIVATE conqueror_plat wtsapi32)
conqueror_version_info(ConquerorOpen "Conqueror folder launcher")
if(NOT MSVC)
    target_link_options(ConquerorOpen PRIVATE -municode -mwindows)
endif()
add_dependencies(Conqueror ConquerorOpen)
# ConquerorAdmin.exe: the elevated helper (src/plat/win/apps/admin_helper.c, docs/plans/m14-locked-files.md). Conqueror
# starts it with the UAC prompt for one operation that failed with "access denied"; it does that operation and exits.
add_executable(ConquerorAdmin WIN32 src/plat/win/apps/admin_helper.c)
target_compile_options(ConquerorAdmin PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorAdmin PRIVATE splorer_core)
conqueror_version_info(ConquerorAdmin "Conqueror administrator helper")
if(NOT MSVC)
    target_link_options(ConquerorAdmin PRIVATE -municode -mwindows)
endif()
add_dependencies(Conqueror ConquerorAdmin)
# ConquerorDialog.dll: the Open and Save dialogs of other apps, for 64-bit apps and for 32-bit apps.
include(cmake/dialogs.cmake)
add_dependencies(Conqueror ConquerorDialog)
option(SPLORER_DIALOG32 "Build the dialog DLL for 32-bit apps (Visual Studio only)" ON)
if(SPLORER_DIALOG32 AND CMAKE_GENERATOR MATCHES "Visual Studio" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    include(ExternalProject)
    ExternalProject_Add(ConquerorDialog32
        SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/cmake/dialog32
        BINARY_DIR ${CMAKE_BINARY_DIR}/dialog32
        CMAKE_GENERATOR "${CMAKE_GENERATOR}"
        CMAKE_GENERATOR_PLATFORM Win32
        CMAKE_ARGS -DDIALOG_VERSION=${PROJECT_VERSION} -DCONQUEROR_RELEASE=${CONQUEROR_RELEASE} -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        BUILD_COMMAND ${CMAKE_COMMAND} --build . --config $<CONFIG>
        BUILD_ALWAYS TRUE
        INSTALL_COMMAND "")
    add_dependencies(Conqueror ConquerorDialog32)
endif()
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
foreach(name nameindex instant seed_sys addr cliargs fs names search roots ops transfer rename arcpath arctools arc dirsize storehist storescan sizes treecache db goz watch media player mpvlib_place openwith plat commands rules script edlibs edfile edsearch edsyntax eddiff edmarks edrecover edwords edlsp edconfig edmd edfixture edwatch edbig compare tags fm quick hashes term git gitlog gitedit recover workspace plugins portable theme side_tree clean cleanmap clean_run winclean pcapps nexus_art cardfacts facts pics pickmsg dialogs persona repos cols photo jpeghead libname library games games_online profiles sidebar setfind viewrule disks disks_job disks_queue disks_doc disks_read disks_hist disks_release explorerkeep copy_jobs disk_images disk_write disk_found pc_start compress wipe disk_tasks disk_trial netboot shutjobs image_remote clone_trial disk_pools disk_newpc xferstat dlopts update panes)
    add_executable(test_${name} tests/test_${name}.c)
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_${name} PRIVATE splorer_core)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()
# The download of ffmpeg and libmpv, which only Windows has (docs/plans/m33-small-setup.md).
if(WIN32)
    include(cmake/media_packages.cmake)
    target_sources(splorer_core PRIVATE src/mediaget.c "${CMAKE_BINARY_DIR}/generated/mediapack_table.c")
    target_include_directories(splorer_core PRIVATE src)
    set_source_files_properties(src/mediatools.c PROPERTIES COMPILE_DEFINITIONS "CONQUEROR_VERSION=\"${CONQUEROR_RELEASE}\"")
    conqueror_media_same(ffmpeg ${splorer_ffmpeg_files})
    if(EXISTS "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
        conqueror_media_same(mpv "${SPLORER_LIBMPV_DIR}/libmpv-2.dll")
    endif()
    if(SPLORER_ARCHIVES)
        add_executable(test_mediaget tests/test_mediaget.c)
        target_compile_options(test_mediaget PRIVATE ${SPLORER_WARNINGS})
        target_link_libraries(test_mediaget PRIVATE splorer_core ws2_32)
        add_dependencies(test_mediaget ConquerorArc)
        add_test(NAME mediaget COMMAND test_mediaget)
    endif()
endif()
if(WIN32)
    target_link_libraries(ConquerorPlayer PRIVATE splorer_core)     # a player without its library shows the download
endif()
# The fast copy engine, which only Windows has. The test compares it with the engine of the shell.
if(WIN32)
    add_executable(test_fastcopy tests/test_fastcopy.c)
    target_compile_options(test_fastcopy PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_fastcopy PRIVATE splorer_core)
    add_test(NAME fastcopy COMMAND test_fastcopy)
    # Measures the two copy engines against each other: bench_copy <source folder> <target folder>. Not a test.
    add_executable(bench_copy tests/bench_copy.c)
    target_compile_options(bench_copy PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(bench_copy PRIVATE splorer_core)
endif()
# The reads of the disk manager. The test includes src/plat/win/disks.c, so it needs no other code of Conqueror.
if(WIN32)
    add_executable(test_plat_disks tests/test_plat_disks.c)
    target_compile_options(test_plat_disks PRIVATE ${SPLORER_WARNINGS})
    target_include_directories(test_plat_disks PRIVATE src/plat)
    target_link_libraries(test_plat_disks PRIVATE cfgmgr32 wbemuuid ole32 oleaut32 uuid propsys shell32 advapi32)
    add_test(NAME plat_disks COMMAND test_plat_disks)
endif()
# The hold on the end of a session. The test includes src/plat/win/session_end.c and replaces the call that ends a session.
if(WIN32)
    add_executable(test_session_end tests/test_session_end.c)
    target_compile_options(test_session_end PRIVATE ${SPLORER_WARNINGS})
    target_include_directories(test_session_end PRIVATE src/plat)
    target_link_libraries(test_session_end PRIVATE comctl32 user32 advapi32)
    add_test(NAME session_end COMMAND test_session_end)
    # The own window of a file dialog, which belongs to a window of the app that asked (src/plat/win/win.h).
    add_executable(test_main_window tests/test_main_window.c)
    target_compile_options(test_main_window PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_main_window PRIVATE splorer_core ole32 user32)
    add_test(NAME main_window COMMAND test_main_window)
endif()
# The elevated side of the disk manager. tests/disks_engine_stub.c is a program in the place of partmove.exe and ssdclone.exe.
if(WIN32)
    add_executable(disks_engine_stub tests/disks_engine_stub.c)
    target_compile_options(disks_engine_stub PRIVATE ${SPLORER_WARNINGS})
    add_executable(test_disks_admin tests/test_disks_admin.c)
    target_compile_options(test_disks_admin PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_disks_admin PRIVATE splorer_core)
    add_dependencies(test_disks_admin disks_engine_stub ConquerorAdmin)
    add_test(NAME disks_admin COMMAND test_disks_admin)
    # Storage pools and iSCSI with a made-up Windows
    add_executable(test_disks_wmi tests/test_disks_wmi.c)
    target_compile_options(test_disks_wmi PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_disks_wmi PRIVATE splorer_core)
    add_test(NAME disks_wmi COMMAND test_disks_wmi)
    if(TARGET DiskReader)
        add_dependencies(test_disks_read ConquerorAdmin DiskReader)
        add_dependencies(test_copy_jobs DiskReader)
        add_dependencies(test_disk_images DiskReader)
        add_dependencies(test_disk_tasks DiskReader)
        add_dependencies(test_disk_found DiskReader)
    endif()
    # The test also gives the arguments of the helper to the real engines (cmake/disks.cmake), for a disk that no PC has.
    set_tests_properties(disks_admin PROPERTIES TIMEOUT 300 ENVIRONMENT "CONQUEROR_TEST_ENGINES=${CMAKE_BINARY_DIR}/disks")
    # The safety rules of tools/test_disks.ps1, with a false Windows: it asks for no disk of this PC
    add_test(NAME disks_script COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_disks_script.ps1
             -Script ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_disks.ps1)
    set_tests_properties(disks_script PROPERTIES TIMEOUT 120)
    # The script for the disk suite: a dry run, and each of its requests through the real parsers (without administrator rights)
    add_test(NAME disk_suite_script COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_disk_suite_script.ps1
             -Script ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_disk_suite.ps1 -Bin $<TARGET_FILE_DIR:ConquerorAdmin>)
    set_tests_properties(disk_suite_script PROPERTIES TIMEOUT 600)
    if(NOT CONQUEROR_DEV_TOOLS)
        add_test(NAME disks_no_test_variables COMMAND ${CMAKE_COMMAND} "-DFILES=$<TARGET_FILE:Conqueror>;$<TARGET_FILE:ConquerorAdmin>"
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_disks_variables.cmake)
    endif()
endif()
add_executable(dialog_host tests/dialog_host.c)   # the native app of tools/test_dialogs.ps1
target_link_libraries(dialog_host PRIVATE ole32 shell32 comdlg32 uuid)
target_compile_definitions(dialog_host PRIVATE UNICODE _UNICODE)
target_include_directories(test_theme PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(test_theme PRIVATE "THEME_SCHEMA=\"${CMAKE_SOURCE_DIR}/docs/theme-sdk/theme.schema.json\"")
target_compile_definitions(test_dialogs PRIVATE "DIALOG_VERSION=L\"${CONQUEROR_RELEASE}\"")
add_dependencies(test_dialogs ConquerorDialog)   # the test loads the DLL, and it is also the picker of the DLL
add_dependencies(test_recover ConquerorAdmin)   # the test runs the elevated helper as a normal process

if(TARGET ConquerorDoc)
    include(cmake/docsearch.cmake)
endif()

# The remote locations process (remote/, Rust) and its tests.
include(cmake/remote.cmake)

# The context engine ConquerorContext.exe (context/, Rust) and its tests. It has no network code. It is a developer
# tool: no install rule names it.
if(CONQUEROR_DEV_TOOLS)
    include(cmake/context.cmake)
endif()

# The cleaner program ravager.exe (Go, ..\Ravager) for the Clean screen.
include(cmake/ravager.cmake)
# test_clean_run runs the real ravager.exe (scan, dry run and list only). It returns 77 (skipped) when it finds none.
# tests/clean_stub.c is a program in the place of ravager.exe for the stop, quit and failure cases: it moves nothing.
set_tests_properties(clean_run PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_executable(clean_stub tests/clean_stub.c)
target_compile_options(clean_stub PRIVATE ${SPLORER_WARNINGS})
add_dependencies(test_clean_run clean_stub ConquerorAdmin)
if(TARGET Ravager)
    add_dependencies(test_clean_run Ravager)
endif()

# The disk engines partmove.exe and ssdclone.exe (Rust, disk-manage with our patches) for the disk manager.
include(cmake/disks.cmake)
# The disk reader ConquerorDisk (Rust, disk/): facts, health, scans and speed.
include(cmake/disk_reader.cmake)

# tests/disks_stub.c is a program in the place of the disk engine for test_disks_job: it writes to no disk. While
# src/plat/ has no plat_disks_session, the test has its own (tests/disks_fake.c).
add_executable(disks_stub tests/disks_stub.c)
target_compile_options(disks_stub PRIVATE ${SPLORER_WARNINGS})
add_dependencies(test_disks_job disks_stub)
conqueror_disks_fake(test_disks_job tests/disks_fake.c)
set_tests_properties(disks_job PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
set_tests_properties(disks_read PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)

# The platform rule (docs/notes/platform-layer.md): only src/plat/ may include Windows headers. Every build checks it, and so does ctest.
# Calls to Windows functions without their headers already fail the build (/we4013).
add_custom_target(check_plat ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plat.cmake
    COMMENT "Checking that only src/plat/ uses Windows headers" VERBATIM)
add_dependencies(splorer_core check_plat)
add_test(NAME check_plat COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
         -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_plat.cmake)

# The voice rules (docs/notes/product-voice.md) for text that a user reads. Every build checks them, and so does ctest.
add_custom_target(check_text ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
            -DNSIS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/NSIS.template.in -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_text.cmake
    COMMENT "Checking the text that users read" VERBATIM)
add_test(NAME check_text COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src
         -DNSIS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/NSIS.template.in -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_text.cmake)

# The archive engine (src/arc): src/plat/win/arc7/adapter.cpp is the only C++ file and the only one that sees
# 7-Zip's headers. test_arcengine runs the engine in process. Its fixture part needs CONQ_ARC_FIXTURE (a folder
# made by tools/make_archive_fixture.ps1); without it that part is skipped (exit code 77).
if(SPLORER_ARCHIVES)
    enable_language(CXX)
    add_library(conq_arcengine STATIC src/plat/win/arc7/adapter.cpp src/arc/engine.c)
    target_compile_options(conq_arcengine PRIVATE ${SPLORER_WARNINGS})
    set_source_files_properties(src/plat/win/arc7/adapter.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${sevenzip_SOURCE_DIR}/CPP" COMPILE_OPTIONS "/EHsc")
    target_link_libraries(conq_arcengine PUBLIC splorer_core)

    add_executable(test_arcengine tests/test_arcengine.c)
    target_compile_options(test_arcengine PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(test_arcengine PRIVATE conq_arcengine)
    target_link_options(test_arcengine PRIVATE /STACK:8388608)
    add_dependencies(test_arcengine sevenzip_dll)
    add_test(NAME arcengine COMMAND test_arcengine "${sz_dll_built}")
    set_tests_properties(arcengine PROPERTIES SKIP_RETURN_CODE 77)

    # ConquerorArc.exe: the worker process for archive jobs (src/arc/worker.c), next to Conqueror.exe and 7z.dll.
    add_executable(ConquerorArc WIN32 src/arc/worker.c)
    target_compile_options(ConquerorArc PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(ConquerorArc PRIVATE conq_arcengine)
    conqueror_version_info(ConquerorArc "Conqueror archive worker")
    target_link_options(ConquerorArc PRIVATE /STACK:8388608 /ENTRY:mainCRTStartup)   # worker.c has main
    add_dependencies(ConquerorArc sevenzip_dll)
    add_dependencies(Conqueror ConquerorArc)
    add_dependencies(test_arc ConquerorArc)
endif()

include(cmake/instant.cmake)      # ConquerorInstant: the copies of instant files
include(cmake/seeds.cmake)        # ConquerorSeeds: the bytes of the seeds

# Large-folder benchmark: bench_fs <folder> (make one with tools/make_fixture.ps1).
if(WIN32)   # the time of a start until the window is complete, for more than one program
    add_executable(bench_open tests/bench_open.c)
    target_link_libraries(bench_open PRIVATE user32 gdi32 psapi)
    add_executable(bench_engine tests/bench_engine.c)
    target_compile_options(bench_engine PRIVATE ${SPLORER_WARNINGS})
    target_link_libraries(bench_engine PRIVATE splorer_core)
endif()
add_executable(bench_fs tests/bench_fs.c)
target_compile_options(bench_fs PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(bench_fs PRIVATE splorer_core)

# The video editor core (src/vedit/) and its tests.
include(cmake/vedit.cmake)

# The setup wizard (cpack -C Release, or tools/make_installer.ps1).
include(cmake/packaging.cmake)

# No program that ships holds a folder of this computer. It reads the programs, so it comes after all of them.
set(path_checked ${remote_exe} ${disks_built} ${ravager_built})
if(DEFINED reader_own)
    list(APPEND path_checked "${reader_own}/ConquerorDisk.exe" "${reader_own}/ConquerorDiskWrite.exe")
endif()
if(TARGET ConquerorDialog32)
    list(APPEND path_checked "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/ConquerorDialog32-${CONQUEROR_RELEASE}.dll")
endif()
conqueror_source_paths_test(
    TARGETS Conqueror ConquerorPlayer ConquerorDoc ConquerorArc ConquerorInstant ConquerorSeeds ConquerorVLC ConquerorOpen
            ConquerorAdmin ConquerorDialog
    FILES ${path_checked})
