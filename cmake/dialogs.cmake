# ConquerorDialog-<version>.dll: the Open and Save dialogs of other apps (src/plat/win/apps/dialog_shim.c,
# docs/plans/m18-file-dialogs.md). An app loads it, so it has the static CRT and no other library of Conqueror. The version
# is in the name, because a DLL that an app has loaded cannot be replaced. The 32-bit DLL needs a separate
# configuration of Visual Studio (cmake/dialog32); SPLORER_DIALOG32=OFF builds without it.
set(dialog_root ${CMAKE_CURRENT_LIST_DIR}/..)
add_library(ConquerorDialog MODULE ${dialog_root}/src/plat/win/apps/dialog_shim.c ${dialog_root}/src/plat/win/apps/dialog_shim.def
            ${dialog_root}/src/json.c)
set_target_properties(ConquerorDialog PROPERTIES
    OUTPUT_NAME "ConquerorDialog${DIALOG_BITS}-${CONQUEROR_RELEASE}" PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_compile_definitions(ConquerorDialog PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(ConquerorDialog PRIVATE ole32 shell32 shlwapi advapi32 user32 uuid)
if(MSVC)
    target_compile_options(ConquerorDialog PRIVATE /W4 /utf-8 /guard:cf)
    target_link_options(ConquerorDialog PRIVATE /guard:cf /DYNAMICBASE /NXCOMPAT)
endif()
