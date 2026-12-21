# The context profiler, ConquerorContext.exe (context/, Rust, no dependency except serde_json). It reads Claude Code
# transcripts and reports where the tokens go (docs/plans/m19-context-engine.md, section 6). The program has no network
# code. Included from CMakeLists.txt.
#
# Cargo builds the program into context/target, and the build copies it beside Conqueror.exe. The lockfile pins every
# dependency (--locked). cargo deny checks the dependency policy (context/deny.toml) when it is installed.

set(CONQUEROR_CONTEXT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/context")
set(CONQUEROR_CONTEXT_TARGET_DIR "${CONQUEROR_CONTEXT_DIR}/target" CACHE PATH "Cargo's target folder for ConquerorContext")

find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
if(NOT CARGO)
    message(WARNING "cargo was not found: ConquerorContext.exe (context profiler) is not built")
    return()
endif()

set(context_built "${CONQUEROR_CONTEXT_TARGET_DIR}/release/ConquerorContext.exe")
# Beside Conqueror.exe: bin/ (Ninja), or bin/<config>/ with a multi-config generator (Visual Studio).
get_property(context_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(context_multi_config)
    set(context_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/ConquerorContext.exe")
else()
    set(context_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ConquerorContext.exe")
endif()
file(GLOB_RECURSE context_sources CONFIGURE_DEPENDS "${CONQUEROR_CONTEXT_DIR}/src/*.rs")
add_custom_command(
    OUTPUT "${context_exe}"
    COMMAND "${CARGO}" build --release --locked --quiet
            --manifest-path "${CONQUEROR_CONTEXT_DIR}/Cargo.toml" --target-dir "${CONQUEROR_CONTEXT_TARGET_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${context_built}" "${context_exe}"
    DEPENDS ${context_sources} "${CONQUEROR_CONTEXT_DIR}/Cargo.toml" "${CONQUEROR_CONTEXT_DIR}/Cargo.lock"
            "${CONQUEROR_CONTEXT_DIR}/prices.json"
    COMMENT "Building ConquerorContext.exe (cargo)"
    USES_TERMINAL VERBATIM)
add_custom_target(ConquerorContext ALL DEPENDS "${context_exe}")

# The dependency policy check: runs when the lockfile or the policy changes, and stops the build when it fails.
find_program(CARGO_DENY cargo-deny HINTS "$ENV{USERPROFILE}/.cargo/bin")
if(CARGO_DENY)
    set(context_audit_stamp "${CMAKE_BINARY_DIR}/context-audit.stamp")
    add_custom_command(
        OUTPUT "${context_audit_stamp}"
        COMMAND "${CARGO_DENY}" --manifest-path "${CONQUEROR_CONTEXT_DIR}/Cargo.toml" check
        COMMAND "${CMAKE_COMMAND}" -E touch "${context_audit_stamp}"
        DEPENDS "${CONQUEROR_CONTEXT_DIR}/Cargo.lock" "${CONQUEROR_CONTEXT_DIR}/deny.toml"
        WORKING_DIRECTORY "${CONQUEROR_CONTEXT_DIR}"
        COMMENT "Checking the context profiler's dependencies (cargo deny)"
        USES_TERMINAL VERBATIM)
    add_custom_target(context_audit ALL DEPENDS "${context_audit_stamp}")
endif()

# The Rust unit and integration tests (reader, calibration, carry, detectors, redaction).
add_test(NAME context_rust
         COMMAND "${CARGO}" test --release --locked --quiet
                 --manifest-path "${CONQUEROR_CONTEXT_DIR}/Cargo.toml" --target-dir "${CONQUEROR_CONTEXT_TARGET_DIR}")
set_tests_properties(context_rust PROPERTIES TIMEOUT 600)
