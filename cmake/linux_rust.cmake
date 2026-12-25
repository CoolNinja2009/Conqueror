# The Rust programs on Linux: ConquerorRemote (remote/), ConquerorDisk and ConquerorDiskWrite (disk/) with their tests, and the
# tests of context/. linux.cmake includes this file.
set(SPLORER_REMOTE_EXE "" CACHE FILEPATH "A ConquerorRemote that is already built (then cargo is not necessary)")
set(CONQUEROR_CARGO_DIR "${CMAKE_BINARY_DIR}/cargo" CACHE PATH "Cargo's target folder")
find_program(CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
set(CONQUEROR_RUST_TARGET "" CACHE STRING "The Rust target of a cross build, for example aarch64-unknown-linux-gnu")
set(cargo_target)
set(cargo_out ${CONQUEROR_CARGO_DIR}/release)
set(cargo_disk_out ${CONQUEROR_CARGO_DIR}/disk/release)
if(CONQUEROR_RUST_TARGET)
    set(cargo_target --target ${CONQUEROR_RUST_TARGET})
    set(cargo_out ${CONQUEROR_CARGO_DIR}/${CONQUEROR_RUST_TARGET}/release)
    set(cargo_disk_out ${CONQUEROR_CARGO_DIR}/disk/${CONQUEROR_RUST_TARGET}/release)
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

# ConquerorDisk (disk/): the disk reader of the Disks view. It only reads (docs/notes/disks-read-protocol.md).
if(CARGO)
    conqueror_cargo_paths(disk_cargo disk)
endif()
set(CONQUEROR_DISK_EXE "" CACHE FILEPATH "A ConquerorDisk that is already built (then cargo is not necessary)")
set(disk_exe ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ConquerorDisk)
if(CONQUEROR_DISK_EXE)
    add_custom_command(OUTPUT ${disk_exe} COMMAND ${CMAKE_COMMAND} -E copy ${CONQUEROR_DISK_EXE} ${disk_exe} DEPENDS ${CONQUEROR_DISK_EXE} VERBATIM)
elseif(CARGO)
    file(GLOB_RECURSE disk_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/disk/src/*.rs")
    add_custom_command(OUTPUT ${disk_exe}
        COMMAND ${disk_cargo} build --release --locked --quiet --bin ConquerorDisk --manifest-path ${CMAKE_SOURCE_DIR}/disk/Cargo.toml --target-dir ${CONQUEROR_CARGO_DIR}/disk ${cargo_target}
        COMMAND ${CMAKE_COMMAND} -E copy ${cargo_disk_out}/ConquerorDisk ${disk_exe}
        DEPENDS ${disk_sources} ${CMAKE_SOURCE_DIR}/disk/Cargo.toml ${CMAKE_SOURCE_DIR}/disk/Cargo.lock
        COMMENT "Building ConquerorDisk (cargo)" VERBATIM)
endif()
if(CONQUEROR_DISK_EXE OR CARGO)
    add_custom_target(ConquerorDisk ALL DEPENDS ${disk_exe})
    add_dependencies(Conqueror ConquerorDisk)
    add_dependencies(test_disks_read ConquerorDisk)
    add_dependencies(test_copy_jobs ConquerorDisk)
endif()
# ConquerorDiskWrite: the only program of the crate that writes to disks (docs/notes/disks-write-protocol.md).
set(CONQUEROR_DISK_WRITE_EXE "" CACHE FILEPATH "A ConquerorDiskWrite that is already built (then cargo is not necessary)")
set(disk_write_exe ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ConquerorDiskWrite)
if(CONQUEROR_DISK_WRITE_EXE)
    add_custom_command(OUTPUT ${disk_write_exe} COMMAND ${CMAKE_COMMAND} -E copy ${CONQUEROR_DISK_WRITE_EXE} ${disk_write_exe} DEPENDS ${CONQUEROR_DISK_WRITE_EXE} VERBATIM)
elseif(CARGO)
    set(disk_write_features write)
    if(CONQUEROR_DEV_TOOLS)
        set(disk_write_features devtools)      # without root, files can be the disks (tests/test_disks_read.c)
    endif()
    add_custom_command(OUTPUT ${disk_write_exe}
        COMMAND ${disk_cargo} build --release --locked --quiet --bin ConquerorDiskWrite --features ${disk_write_features} --manifest-path ${CMAKE_SOURCE_DIR}/disk/Cargo.toml
                --target-dir ${CONQUEROR_CARGO_DIR}/disk ${cargo_target}
        COMMAND ${CMAKE_COMMAND} -E copy ${cargo_disk_out}/ConquerorDiskWrite ${disk_write_exe}
        DEPENDS ${disk_sources} ${disk_exe} ${CMAKE_SOURCE_DIR}/disk/Cargo.toml ${CMAKE_SOURCE_DIR}/disk/Cargo.lock     # after the reader: both use one folder
        COMMENT "Building ConquerorDiskWrite (cargo)" VERBATIM)
endif()
if(CONQUEROR_DISK_WRITE_EXE OR CARGO)
    add_custom_target(ConquerorDiskWrite ALL DEPENDS ${disk_write_exe})
    add_dependencies(Conqueror ConquerorDiskWrite)
    add_dependencies(test_disks_read ConquerorDiskWrite)
endif()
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
    foreach(name remote disk context)
        set(features)
        if(name STREQUAL disk)
            set(features --features devtools)      # the tests of the writer use files and memory in the place of disks
        endif()
        add_test(NAME ${name}_rust COMMAND ${CARGO} test --release --locked --quiet ${features} --manifest-path ${CMAKE_SOURCE_DIR}/${name}/Cargo.toml
            --target-dir ${CONQUEROR_CARGO_DIR}/${name}-test)
        set_tests_properties(${name}_rust PROPERTIES TIMEOUT 1200 ENVIRONMENT "CONQUEROR_NO_KEYRING=1")
    endforeach()
endif()
