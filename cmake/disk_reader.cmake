# The disk reader ConquerorDisk (disk/, Rust) for the Disks view (docs/plans/m24-disk-suite.md, docs/notes/disks-read-protocol.md).
# Included from CMakeLists.txt after cmake/disks.cmake.
#
# The crate also has ConquerorDiskWrite, the only program of it that writes to disks (docs/notes/disks-write-protocol.md).
# As with the disk engines, ConquerorAdmin has the SHA-256 of both programs and starts no other file, so nothing may sign, strip or change
# the program after the build. The reader has no code that writes to a disk: only the cargo feature `write` adds it. Without cargo there is no program: the view then shows only what needs no reader.

set(CONQUEROR_DISK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/disk")
set(CONQUEROR_DISK_TARGET_DIR "${CONQUEROR_DISK_DIR}/target" CACHE PATH "Cargo's target folder for ConquerorDisk")
set(reader_own "${CMAKE_BINARY_DIR}/disk_reader")

find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
if(NOT CARGO)
    message(WARNING "cargo was not found: ConquerorDisk (the disk reader) is not built")
    file(CONFIGURE OUTPUT "${reader_own}/none.c" CONTENT "#include <stdint.h>\nconst uint8_t wd_reader_hash[32] = { 0 };\nconst uint8_t wd_writer_hash[32] = { 0 };\n")
    target_sources(ConquerorAdmin PRIVATE "${reader_own}/none.c")
    return()
endif()

get_property(reader_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(reader_out "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(reader_multi_config)
    string(APPEND reader_out "/$<CONFIG>")
endif()
# The C runtime is in the program, and it loads DLLs only from System32 (as in cmake/disks.cmake).
conqueror_cargo_paths(reader_cargo disk FLAGS "-Ctarget-feature=+crt-static" "-Clink-arg=/DEPENDENTLOADFLAG:0x800")      # without the folders of this computer
file(GLOB_RECURSE reader_sources CONFIGURE_DEPENDS "${CONQUEROR_DISK_DIR}/src/*.rs")
add_custom_command(
    OUTPUT "${reader_own}/ConquerorDisk.exe" "${reader_own}/ConquerorDiskWrite.exe" "${reader_own}/reader_hash.c"
    COMMAND ${reader_cargo} build --release --locked --quiet --bin ConquerorDisk
            --manifest-path "${CONQUEROR_DISK_DIR}/Cargo.toml" --target-dir "${CONQUEROR_DISK_TARGET_DIR}"
    COMMAND ${reader_cargo} build --release --locked --quiet --bin ConquerorDiskWrite --features write
            --manifest-path "${CONQUEROR_DISK_DIR}/Cargo.toml" --target-dir "${CONQUEROR_DISK_TARGET_DIR}"
    COMMAND "${CMAKE_COMMAND}" "-DFROM=${CONQUEROR_DISK_TARGET_DIR}/release" "-DTO=${reader_own}" -P "${CMAKE_CURRENT_LIST_DIR}/disk_reader_hash.cmake"
    DEPENDS ${reader_sources} "${CONQUEROR_DISK_DIR}/Cargo.toml" "${CONQUEROR_DISK_DIR}/Cargo.lock" "${CMAKE_CURRENT_LIST_DIR}/disk_reader_hash.cmake"
    COMMENT "Building ConquerorDisk.exe and ConquerorDiskWrite.exe (cargo)"
    USES_TERMINAL VERBATIM)
add_custom_command(
    OUTPUT "${reader_out}/ConquerorDisk.exe" "${reader_out}/ConquerorDiskWrite.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${reader_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${reader_own}/ConquerorDisk.exe" "${reader_own}/ConquerorDiskWrite.exe" "${reader_out}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${reader_out}/ConquerorDisk.exe" "${reader_out}/ConquerorDiskWrite.exe"
    DEPENDS "${reader_own}/ConquerorDisk.exe" "${reader_own}/ConquerorDiskWrite.exe"
    COMMENT "Copying ConquerorDisk.exe and ConquerorDiskWrite.exe" VERBATIM)
add_custom_target(DiskReader ALL DEPENDS "${reader_out}/ConquerorDisk.exe" "${reader_out}/ConquerorDiskWrite.exe" "${reader_own}/reader_hash.c")
target_sources(ConquerorAdmin PRIVATE "${reader_own}/reader_hash.c")
add_dependencies(ConquerorAdmin DiskReader)
add_dependencies(Conqueror DiskReader)
add_test(NAME disk_reader_hash COMMAND "${CMAKE_COMMAND}" "-DFROM=${reader_out}" "-DCHECK=${reader_own}/reader_hash.c"
         -P "${CMAKE_CURRENT_LIST_DIR}/disk_reader_hash.cmake")

# The tests of the reader: readers of file systems, tables, health, scans. They open no disk.
add_test(NAME disk_reader
         COMMAND ${reader_cargo} test --release --locked --quiet --features devtools
                 --manifest-path "${CONQUEROR_DISK_DIR}/Cargo.toml" --target-dir "${CONQUEROR_DISK_TARGET_DIR}")
set_tests_properties(disk_reader PROPERTIES TIMEOUT 2400)

find_program(CONQUEROR_POWERSHELL NAMES powershell pwsh)
set(reader_notices "${CMAKE_BINARY_DIR}/notices/disk-reader-crates.txt")
# With disk writes, ConquerorDiskWrite.exe ships too, and its feature adds crates.
set(reader_programs -Program "ConquerorDisk.exe")
if(CONQUEROR_DISK_WRITES)
    set(reader_programs -Program "ConquerorDisk.exe and ConquerorDiskWrite.exe" -Features write)
endif()
add_custom_command(
    OUTPUT "${reader_notices}"
    COMMAND "${CONQUEROR_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
            -Manifest "${CONQUEROR_DISK_DIR}/Cargo.toml" -Out "${reader_notices}" -Cargo "${CARGO}" ${reader_programs}
    DEPENDS "${CONQUEROR_DISK_DIR}/Cargo.lock" "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
    COMMENT "Collecting the license notices of the Rust crates of the disk reader"
    VERBATIM)
add_custom_target(disk_reader_notices ALL DEPENDS "${reader_notices}")
add_dependencies(Conqueror disk_reader_notices)
