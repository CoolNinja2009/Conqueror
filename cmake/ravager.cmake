# The cleaner program ravager.exe (Go, the folder ..\Ravager) for the Clean screen (docs/plans/m16-clean-screen.md).
# Included from CMakeLists.txt after cmake/remote.cmake.
#
# SPLORER_RAVAGER_EXE names a program that is already built: then Go is not necessary and the build only copies it.
# Else Go builds it from SPLORER_RAVAGER_DIR into the build folder, and the build copies it beside Conqueror.exe.
# When Go, the folder and the program are all missing, the build gives a warning and has no Ravager target. The
# Conqueror target still builds, and the Clean screen says that the program is not there.

set(SPLORER_RAVAGER_DIR "${CMAKE_SOURCE_DIR}/../Ravager" CACHE PATH "The source folder of Ravager (Go)")
set(SPLORER_RAVAGER_EXE "" CACHE FILEPATH "A ravager.exe that is already built (then Go is not necessary)")

find_program(GO_EXECUTABLE go HINTS "C:/Program Files/Go/bin" "$ENV{GOROOT}/bin")

# Beside Conqueror.exe: bin/ (Ninja), or bin/<config>/ with a multi-config generator (Visual Studio).
get_property(ravager_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(ravager_multi_config)
    set(ravager_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/ravager.exe")
else()
    set(ravager_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager.exe")
endif()

if(SPLORER_RAVAGER_EXE AND EXISTS "${SPLORER_RAVAGER_EXE}")
    set(ravager_built "${SPLORER_RAVAGER_EXE}")
    add_custom_command(
        OUTPUT "${ravager_exe}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${ravager_built}" "${ravager_exe}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${ravager_exe}"
        DEPENDS "${ravager_built}"
        COMMENT "Copying ravager.exe" VERBATIM)
elseif(GO_EXECUTABLE AND EXISTS "${SPLORER_RAVAGER_DIR}/go.mod")
    set(ravager_built "${CMAKE_BINARY_DIR}/ravager/ravager.exe")
    # The Go files of the program and the files that it embeds (go:embed in internal/rules and internal/rank). Test
    # files and test data are not part of the program, so a change to them does not build it again.
    file(GLOB_RECURSE ravager_sources CONFIGURE_DEPENDS
         "${SPLORER_RAVAGER_DIR}/cmd/*.go" "${SPLORER_RAVAGER_DIR}/internal/*.go")
    list(FILTER ravager_sources EXCLUDE REGEX "(_test\\.go$)|(/testdata/)")
    file(GLOB ravager_embeds CONFIGURE_DEPENDS
         "${SPLORER_RAVAGER_DIR}/internal/rules/pack/*.yaml" "${SPLORER_RAVAGER_DIR}/internal/rules/pack/checks.txt"
         "${SPLORER_RAVAGER_DIR}/internal/rank/model/*")
    set(target ravager)
    set(description "Conqueror cleaner")
    # Ravager is under the MIT license, not the license of Conqueror. The other programs need the old value again.
    set(conqueror_copyright "${CONQUEROR_COPYRIGHT}")
    set(CONQUEROR_COPYRIGHT "Copyright (C) 2026 CoolN. Licensed under the MIT license.")
    configure_file("${CMAKE_SOURCE_DIR}/src/version.rc.in" "${CMAKE_BINARY_DIR}/version/ravager.rc" @ONLY)
    set(CONQUEROR_COPYRIGHT "${conqueror_copyright}")
    # copy (not copy_if_different) and touch: the output must be newer than its inputs after each run, also when
    # the bytes did not change, or the build runs Go each time.
    add_custom_command(
        OUTPUT "${ravager_exe}"
        COMMAND "${CMAKE_COMMAND}" "-DGO=${GO_EXECUTABLE}" "-DSRC=${SPLORER_RAVAGER_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/ravager/src"
                "-DTOOL=${CMAKE_SOURCE_DIR}/tools/version_syso/main.go" "-DRC=${CMAKE_BINARY_DIR}/version/ravager.rc" "-DOUT=${ravager_built}"
                -P "${CMAKE_SOURCE_DIR}/cmake/ravager_build.cmake"
        COMMAND "${CMAKE_COMMAND}" -E copy "${ravager_built}" "${ravager_exe}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${ravager_exe}"
        DEPENDS ${ravager_embeds} ${ravager_sources} "${SPLORER_RAVAGER_DIR}/go.mod" "${SPLORER_RAVAGER_DIR}/go.sum"
                "${CMAKE_SOURCE_DIR}/tools/version_syso/main.go" "${CMAKE_SOURCE_DIR}/cmake/ravager_build.cmake" "${CMAKE_BINARY_DIR}/version/ravager.rc"
        COMMENT "Building ravager.exe (go)"
        USES_TERMINAL VERBATIM)
else()
    message(WARNING "ravager.exe is not built: Go was not found, or ${SPLORER_RAVAGER_DIR} has no go.mod, and "
                    "SPLORER_RAVAGER_EXE is not set. The Clean screen will say that the cleaner program is missing.")
    return()
endif()
add_custom_target(Ravager ALL DEPENDS "${ravager_exe}")
