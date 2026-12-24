# The disk engines partmove.exe and ssdclone.exe (disk-manage, Rust, MIT OR Apache-2.0) for the disk manager
# (docs/plans/m23-disk-manager.md). ConquerorAdmin starts them (src/plat/win/disks_admin.c). Included from
# CMakeLists.txt after cmake/ravager.cmake.
#
# The source is the archive of exactly one commit, checked against its SHA-256. cmake/patches/disk-manage/*.patch
# change it: each file tells its subject in its first line. The
# patched source and cargo's target folder are in SPLORER_DEPS_CACHE. The name of the folder has a hash of the
# patches, so a changed patch gives a new folder, and all build folders share one.
#
# Without cargo, git or the source, the build gives a warning and has no DiskEngines target. The disk manager then
# shows the disks and cannot change them.
#
# ConquerorAdmin has the SHA-256 of the two programs and starts no other file (wd_engine_open in disks_admin.c). So the
# programs that ship are the copies in ${CMAKE_BINARY_DIR}/disks, whose hash is in disks_hashes.c. Do not sign, strip
# or change them after that: cmake/sign_staged.cmake does not name them.

set(DISK_MANAGE_VERSION 0.6.6)
set(disks_commit e7407a39ed96100d08fc746be94461d90ddc2852)   # the tag v0.6.6
set(disks_sha256 8e4baaac98a1f7f439a82829735f0eccf7ca6693b003571e7f093f00c032c3f8)
set(SPLORER_DEPS_CACHE "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Shared download and build cache")

# Without the engines all hashes are 0, and ConquerorAdmin starts no engine.
set(disks_own "${CMAKE_BINARY_DIR}/disks")
set(disks_no_hashes "${disks_own}/no_engine.c")
file(CONFIGURE OUTPUT "${disks_no_hashes}" CONTENT "#include \"plat/win/disks_engine.h\"\nconst WdHashes wd_engine_hashes = { { 0 }, { 0 } };\n")
target_include_directories(ConquerorAdmin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
find_package(Git QUIET)
if(NOT CARGO OR NOT GIT_FOUND)
    message(WARNING "partmove.exe and ssdclone.exe are not built: cargo or git was not found. The disk manager will "
                    "show the disks and will not change them.")
    target_sources(ConquerorAdmin PRIVATE "${disks_no_hashes}")
    return()
endif()

file(GLOB disks_patches CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/patches/disk-manage/*.patch")
list(SORT disks_patches)
set(disks_key "${disks_commit}")
foreach(patch IN LISTS disks_patches)
    file(SHA256 "${patch}" hash)
    string(APPEND disks_key "${hash}")
endforeach()
string(SHA256 disks_key "${disks_key}")
string(SUBSTRING "${disks_key}" 0 12 disks_key)
set(disks_dir "${SPLORER_DEPS_CACHE}/disk-manage-${DISK_MANAGE_VERSION}-${disks_key}")
set(disks_src "${disks_dir}/src")

if(NOT EXISTS "${disks_dir}/ready")
    set(disks_archive "${SPLORER_DEPS_CACHE}/disk-manage-${disks_commit}.tar.gz")
    set(disks_hash "")
    if(EXISTS "${disks_archive}")
        file(SHA256 "${disks_archive}" disks_hash)
    endif()
    if(NOT disks_hash STREQUAL disks_sha256)
        # without EXPECTED_HASH: a computer without a network must still configure
        file(DOWNLOAD "https://github.com/tsuyoshi-otake/disk-manage/archive/${disks_commit}.tar.gz"
             "${disks_archive}" STATUS disks_status TLS_VERIFY ON)
        list(GET disks_status 0 disks_rc)
        if(NOT disks_rc EQUAL 0)
            file(REMOVE "${disks_archive}")
            message(WARNING "partmove.exe and ssdclone.exe are not built: the source of disk-manage could not be "
                            "downloaded (${disks_status}). The disk manager will not change disks.")
            target_sources(ConquerorAdmin PRIVATE "${disks_no_hashes}")
            return()
        endif()
        file(SHA256 "${disks_archive}" disks_hash)
    endif()
    if(NOT disks_hash STREQUAL disks_sha256)
        file(REMOVE "${disks_archive}")
        message(FATAL_ERROR "The source of disk-manage has the wrong SHA-256: ${disks_hash}, expected ${disks_sha256}")
    endif()
    file(REMOVE_RECURSE "${disks_dir}/unpack" "${disks_src}")
    file(ARCHIVE_EXTRACT INPUT "${disks_archive}" DESTINATION "${disks_dir}/unpack")
    file(RENAME "${disks_dir}/unpack/disk-manage-${disks_commit}" "${disks_src}")
    foreach(patch IN LISTS disks_patches)
        # The cache is usually inside the Conqueror repository. git apply then skips the paths that it thinks are
        # outside its folder, without an error: the ceiling hides the repository.
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${disks_dir}"
                                "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${patch}"
                        WORKING_DIRECTORY "${disks_src}" RESULT_VARIABLE disks_rc ERROR_VARIABLE disks_error)
        if(NOT disks_rc EQUAL 0)
            message(FATAL_ERROR "The patch does not apply to disk-manage ${DISK_MANAGE_VERSION}: ${patch}\n${disks_error}")
        endif()
    endforeach()
    # An engine without the patches must never ship: it writes without a comparison of the disk.
    file(READ "${disks_src}/src/confirm.rs" disks_check)
    if(NOT disks_check MATCHES "requires --expect-device" OR NOT EXISTS "${disks_src}/src/stop.rs")
        message(FATAL_ERROR "The patches of cmake/patches/disk-manage are not in ${disks_src}")
    endif()
    file(WRITE "${disks_dir}/ready" "${disks_commit}\n")
endif()

# Beside Conqueror.exe: bin/ (Ninja), or bin/<config>/ with a multi-config generator (Visual Studio).
get_property(disks_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(disks_out "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(disks_multi_config)
    string(APPEND disks_out "/$<CONFIG>")
endif()
set(disks_target "${disks_dir}/target")
set(disks_built "${disks_own}/partmove.exe" "${disks_own}/ssdclone.exe")
# The C runtime is in the programs, because vcruntime140.dll is in the folder of Conqueror, where a normal user can often
# write. The programs then need only DLLs of Windows, and DEPENDENTLOADFLAG (LOAD_LIBRARY_SEARCH_SYSTEM32) lets Windows
# look for those only in System32.
conqueror_cargo_paths(disks_cargo disks FLAGS "-Ctarget-feature=+crt-static" "-Clink-arg=/DEPENDENTLOADFLAG:0x800"
                      DIRS "${SPLORER_DEPS_CACHE}")
file(GLOB_RECURSE disks_sources "${disks_src}/src/*.rs")
add_custom_command(
    OUTPUT ${disks_built} "${disks_own}/disks_hashes.c"
    COMMAND ${disks_cargo} build --release --locked --quiet --bin partmove --bin ssdclone
            --manifest-path "${disks_src}/Cargo.toml" --target-dir "${disks_target}"
    COMMAND "${CMAKE_COMMAND}" "-DFROM=${disks_target}/release" "-DTO=${disks_own}" -P "${CMAKE_CURRENT_LIST_DIR}/disks_hashes.cmake"
    DEPENDS ${disks_sources} "${disks_src}/Cargo.toml" "${disks_src}/Cargo.lock" "${disks_dir}/ready" "${CMAKE_CURRENT_LIST_DIR}/disks_hashes.cmake"
            "${CMAKE_BINARY_DIR}/cargo-disks.toml"
    COMMENT "Building partmove.exe and ssdclone.exe (cargo)"
    USES_TERMINAL VERBATIM)
add_custom_command(
    OUTPUT "${disks_out}/partmove.exe" "${disks_out}/ssdclone.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${disks_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy ${disks_built} "${disks_out}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${disks_out}/partmove.exe" "${disks_out}/ssdclone.exe"
    DEPENDS ${disks_built}
    COMMENT "Copying the disk engines" VERBATIM)
add_custom_target(DiskEngines ALL DEPENDS "${disks_out}/partmove.exe" "${disks_out}/ssdclone.exe" "${disks_own}/disks_hashes.c")
target_sources(ConquerorAdmin PRIVATE "${disks_own}/disks_hashes.c")
add_dependencies(ConquerorAdmin DiskEngines)
# The helper beside the engines starts exactly these files.
add_test(NAME disk_hashes COMMAND "${CMAKE_COMMAND}" "-DFROM=${disks_out}" "-DCHECK=${disks_own}/disks_hashes.c"
         -P "${CMAKE_CURRENT_LIST_DIR}/disks_hashes.cmake")

# The tests of the engines, with the tests of the patches: no write to another disk, and stop and resume.
add_test(NAME disk_engines
         COMMAND ${disks_cargo} test --release --locked --quiet
                 --manifest-path "${disks_src}/Cargo.toml" --target-dir "${disks_target}")
set_tests_properties(disk_engines PROPERTIES TIMEOUT 1800)

# The license notices of the Rust crates in the two programs (as in cmake/remote.cmake).
find_program(CONQUEROR_POWERSHELL NAMES powershell pwsh)
set(disks_notices "${CMAKE_BINARY_DIR}/notices/disk-manage-crates.txt")
add_custom_command(
    OUTPUT "${disks_notices}"
    COMMAND "${CONQUEROR_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
            -Manifest "${disks_src}/Cargo.toml" -Out "${disks_notices}" -Cargo "${CARGO}" -Program "partmove.exe and ssdclone.exe"
    DEPENDS "${disks_src}/Cargo.lock" "${CMAKE_CURRENT_SOURCE_DIR}/tools/rust_notices.ps1"
    COMMENT "Collecting the license notices of the Rust crates of the disk engines"
    VERBATIM)
add_custom_target(disks_notices ALL DEPENDS "${disks_notices}")
# tools/make_installer.ps1 builds only the Conqueror target.
add_dependencies(Conqueror DiskEngines disks_notices)
