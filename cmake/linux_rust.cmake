# The Rust programs on Linux: ConquerorRemote (remote/, remote locations, the network and downloads) with its tests, and the
# tests of context/. linux.cmake includes this file.
set(SPLORER_REMOTE_EXE "" CACHE FILEPATH "A ConquerorRemote that is already built (then cargo is not necessary)")
set(CONQUEROR_CARGO_DIR "${CMAKE_BINARY_DIR}/cargo" CACHE PATH "Cargo's target folder")
find_program(CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
set(CONQUEROR_RUST_TARGET "" CACHE STRING "The Rust target of a cross build, for example aarch64-unknown-linux-gnu")
set(cargo_target)
set(cargo_out ${CONQUEROR_CARGO_DIR}/release)
if(CONQUEROR_RUST_TARGET)
    set(cargo_target --target ${CONQUEROR_RUST_TARGET})
    set(cargo_out ${CONQUEROR_CARGO_DIR}/${CONQUEROR_RUST_TARGET}/release)
endif()
set(remote_exe ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ConquerorRemote)
if(SPLORER_REMOTE_EXE)
    add_custom_command(OUTPUT ${remote_exe} COMMAND ${CMAKE_COMMAND} -E copy ${SPLORER_REMOTE_EXE} ${remote_exe} DEPENDS ${SPLORER_REMOTE_EXE} VERBATIM)
elseif(CARGO)
    conqueror_cargo_paths(remote_cargo remote)      # cargo, without the folders of this computer (source_paths.cmake)
    file(GLOB_RECURSE remote_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/remote/src/*.rs")
    add_custom_command(OUTPUT ${remote_exe}
        COMMAND ${remote_cargo} build --release --locked --quiet --manifest-path ${CMAKE_SOURCE_DIR}/remote/Cargo.toml --target-dir ${CONQUEROR_CARGO_DIR} ${cargo_target}
        COMMAND ${CMAKE_COMMAND} -E copy ${cargo_out}/ConquerorRemote ${remote_exe}
        DEPENDS ${remote_sources} ${CMAKE_SOURCE_DIR}/remote/Cargo.toml ${CMAKE_SOURCE_DIR}/remote/Cargo.lock
                ${CMAKE_BINARY_DIR}/cargo-remote.toml
        COMMENT "Building ConquerorRemote (cargo)" USES_TERMINAL VERBATIM)
else()
    message(WARNING "cargo was not found: ConquerorRemote is not built, so there are no remote locations and downloads")
    return()
endif()
add_custom_target(ConquerorRemote ALL DEPENDS ${remote_exe})
foreach(name remote net)     # the C client against the real process, in a fixture folder
    conqueror_test_source(test_${name} source)
    add_executable(test_${name} ${source})
    target_include_directories(test_${name} PRIVATE tests tests/posix)
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS} -Wno-format)
    target_link_libraries(test_${name} PRIVATE splorer_core)
    add_dependencies(test_${name} ConquerorRemote)
    add_test(NAME ${name} COMMAND test_${name} ${remote_exe})
    set_tests_properties(${name} PROPERTIES TIMEOUT 120 ENVIRONMENT "CONQUEROR_NO_KEYRING=1")   # the tests leave the keyring of the user alone
endforeach()
add_executable(test_servers tests/posix/test_servers.c)     # not in ctest: tools/linux/servers/run.sh starts real servers for it
target_include_directories(test_servers PRIVATE tests)
target_compile_options(test_servers PRIVATE ${SPLORER_WARNINGS} -Wno-unused-function)
target_link_libraries(test_servers PRIVATE splorer_core)
if(CARGO)
    foreach(name remote context)
        add_test(NAME ${name}_rust COMMAND ${CARGO} test --release --locked --quiet --manifest-path ${CMAKE_SOURCE_DIR}/${name}/Cargo.toml
            --target-dir ${CONQUEROR_CARGO_DIR}/${name}-test)
        set_tests_properties(${name}_rust PROPERTIES TIMEOUT 1200 ENVIRONMENT "CONQUEROR_NO_KEYRING=1")
    endforeach()
endif()
