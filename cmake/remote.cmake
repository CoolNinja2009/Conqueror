# The remote locations process, ConquerorRemote.exe (remote/, Rust), and its C client (src/remote.c, in
# splorer_core). Included from CMakeLists.txt.
#
# Cargo builds the process into remote/target (one target folder for all build folders, so the dependencies compile
# one time), and the build copies it beside Conqueror.exe. The lockfile pins every dependency (--locked).
# remote/build.rs gives the program its version data, from src/version.rc.in and from CMakeLists.txt.
# cargo deny and cargo audit check the dependencies each time Cargo.lock or deny.toml changes. Install them with
# "cargo install --locked cargo-audit cargo-deny". Without them the build gives a warning and skips the check.

set(CONQUEROR_REMOTE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/remote")
set(CONQUEROR_REMOTE_TARGET_DIR "${CONQUEROR_REMOTE_DIR}/target" CACHE PATH "Cargo's target folder for ConquerorRemote")
option(CONQUEROR_REMOTE_AUDIT "Check the remote process's dependencies with cargo deny and cargo audit" ON)

find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
if(NOT CARGO)
    message(WARNING "cargo was not found: ConquerorRemote.exe (remote locations) is not built")
    return()
endif()

conqueror_cargo_paths(remote_cargo remote)      # cargo, without the folders of this computer (source_paths.cmake)
set(remote_built "${CONQUEROR_REMOTE_TARGET_DIR}/release/ConquerorRemote.exe")
# Beside Conqueror.exe: bin/ (Ninja), or bin/<config>/ with a multi-config generator (Visual Studio).
get_property(remote_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(remote_multi_config)
    set(remote_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>/ConquerorRemote.exe")
else()
    set(remote_exe "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ConquerorRemote.exe")
endif()
file(GLOB_RECURSE remote_sources CONFIGURE_DEPENDS "${CONQUEROR_REMOTE_DIR}/src/*.rs")
add_custom_command(
    OUTPUT "${remote_exe}"
    COMMAND ${remote_cargo} build --release --locked --quiet
            --manifest-path "${CONQUEROR_REMOTE_DIR}/Cargo.toml" --target-dir "${CONQUEROR_REMOTE_TARGET_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${remote_built}" "${remote_exe}"
    DEPENDS ${remote_sources} "${CONQUEROR_REMOTE_DIR}/Cargo.toml" "${CONQUEROR_REMOTE_DIR}/Cargo.lock"
            "${CMAKE_BINARY_DIR}/cargo-remote.toml"
            "${CONQUEROR_REMOTE_DIR}/build.rs" "${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in"
            "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
    COMMENT "Building ConquerorRemote.exe (cargo)"
    USES_TERMINAL VERBATIM)
add_custom_target(ConquerorRemote ALL DEPENDS "${remote_exe}")

# The dependency check: runs when the lockfile or the policy changes, and stops the build when it fails.
find_program(CARGO_DENY cargo-deny HINTS "$ENV{USERPROFILE}/.cargo/bin")
find_program(CARGO_AUDIT cargo-audit HINTS "$ENV{USERPROFILE}/.cargo/bin")
if(CONQUEROR_REMOTE_AUDIT AND CARGO_DENY AND CARGO_AUDIT)
    set(remote_audit_stamp "${CMAKE_BINARY_DIR}/remote-audit.stamp")
    add_custom_command(
        OUTPUT "${remote_audit_stamp}"
        COMMAND "${CARGO_DENY}" --manifest-path "${CONQUEROR_REMOTE_DIR}/Cargo.toml" check
        COMMAND "${CARGO_AUDIT}" audit --file "${CONQUEROR_REMOTE_DIR}/Cargo.lock"
        COMMAND "${CMAKE_COMMAND}" -E touch "${remote_audit_stamp}"
        DEPENDS "${CONQUEROR_REMOTE_DIR}/Cargo.lock" "${CONQUEROR_REMOTE_DIR}/deny.toml"
        WORKING_DIRECTORY "${CONQUEROR_REMOTE_DIR}"
        COMMENT "Checking the remote process's dependencies (cargo deny, cargo audit)"
        USES_TERMINAL VERBATIM)
    add_custom_target(remote_audit ALL DEPENDS "${remote_audit_stamp}")
elseif(CONQUEROR_REMOTE_AUDIT)
    message(WARNING "cargo-deny or cargo-audit was not found: the remote process's dependencies are not checked. "
                    "Install them with: cargo install --locked cargo-audit cargo-deny")
endif()

# The Rust unit tests (the protocol parser, paths, the WebDAV and S3 parsers, request signing).
add_test(NAME remote_rust
         COMMAND ${remote_cargo} test --release --locked --quiet
                 --manifest-path "${CONQUEROR_REMOTE_DIR}/Cargo.toml" --target-dir "${CONQUEROR_REMOTE_TARGET_DIR}")
set_tests_properties(remote_rust PROPERTIES TIMEOUT 1200)

# The version data of the process agrees with the data of a C program.
add_test(NAME remote_version COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass
         -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_remote_version.ps1 -Program "${remote_exe}"
         -Reference "$<TARGET_FILE:ConquerorOpen>")
set_tests_properties(remote_version PROPERTIES TIMEOUT 60)

# The C client against the real process, with test:// locations in a fixture folder.
add_executable(test_remote tests/test_remote.c)
target_compile_options(test_remote PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_remote PRIVATE splorer_core)
add_dependencies(test_remote ConquerorRemote)
add_test(NAME remote COMMAND test_remote "${remote_exe}")
set_tests_properties(remote PROPERTIES TIMEOUT 120)

# The Conqueror network setup (identity, unlock, password check, recovery file) against the real process, in a
# fixture folder (CONQUEROR_NET_DIR).
add_executable(test_net tests/test_net.c)
target_compile_options(test_net PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_net PRIVATE splorer_core)
add_dependencies(test_net ConquerorRemote)
add_test(NAME net COMMAND test_net "${remote_exe}")
set_tests_properties(net PROPERTIES TIMEOUT 120)

# The installer ships the process beside Conqueror.exe. CONQUEROR_REMOTE tells cmake/NSIS.template.in to offer the
# "Allow Conqueror network through the firewall" option (cmake/packaging.cmake adds this define).
install(PROGRAMS "${remote_built}" DESTINATION . COMPONENT app)
# The license notices of the Rust crates in the process (tools/rust_notices.ps1), made again when Cargo.lock changes.
find_program(CONQUEROR_POWERSHELL NAMES powershell pwsh)
set(remote_notices "${CMAKE_BINARY_DIR}/notices/ConquerorRemote-crates.txt")
add_custom_command(
    OUTPUT "${remote_notices}"
    COMMAND "${CONQUEROR_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
            -Manifest "${CONQUEROR_REMOTE_DIR}/Cargo.toml" -Out "${remote_notices}" -Cargo "${CARGO}"
    DEPENDS "${CONQUEROR_REMOTE_DIR}/Cargo.lock" "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
    COMMENT "Collecting the license notices of the Rust crates"
    VERBATIM)
add_custom_target(remote_notices ALL DEPENDS "${remote_notices}")
# CPack needs the notices, also after a build of only the Conqueror target in a new build folder.
add_dependencies(Conqueror remote_notices)
install(FILES "${remote_notices}" DESTINATION licenses RENAME "Rust crates (ConquerorRemote).txt" COMPONENT app)
set(conqueror_nsis_remote "!define CONQUEROR_REMOTE
")
