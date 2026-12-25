# Builds ravager.exe with version data (cmake -P, from cmake/ravager.cmake). The Go linker takes version data only from a file in
# the folder of the program. So this makes a copy of the source in the build folder, and the Ravager repository stays as it is.
# GO, SRC (Ravager), WORK (a folder that this script owns), TOOL (tools/version_syso/main.go), RC (the filled version.rc.in), OUT
file(REMOVE_RECURSE "${WORK}")
file(COPY "${SRC}/cmd" "${SRC}/internal" "${SRC}/go.mod" "${SRC}/go.sum" DESTINATION "${WORK}" PATTERN "*_test.go" EXCLUDE PATTERN "testdata" EXCLUDE)
execute_process(COMMAND "${GO}" run "${TOOL}" "${RC}" "${WORK}/cmd/ravager/version_windows_amd64.syso" WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${GO}" build -trimpath -o "${OUT}" ./cmd/ravager WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
