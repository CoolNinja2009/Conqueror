# No program holds a folder of the computer that built it. A full path gives the user name of that person.
#
# C and C++: __FILE__ is in the programs (the bare_* macros of Bare and app.h, SDL_assert). /d1trimfile (MSVC) and
# -ffile-prefix-map (GCC, Clang) remove the start of such a path. CMakeLists.txt includes this file before Bare, so the
# flags are also for Bare, SDL3 and all other fetched code. A build with its own project (cmake/dialog32) does not get
# them.
# Rust: panic messages hold the paths of the crates and of the standard library. conqueror_cargo_paths makes a
# configuration file for cargo that replaces them.
# tests/test_source_paths.c reads the programs after the build and fails when a path is in one of them.

# The folder of the user: of the profile on Windows, else of HOME
if(CMAKE_HOST_WIN32)
    file(TO_CMAKE_PATH "$ENV{USERPROFILE}" conqueror_home_dir)
else()
    set(conqueror_home_dir "$ENV{HOME}")
endif()
get_filename_component(conqueror_bare_dir "${BARE_DIR}" ABSOLUTE)

# The folders that a build reads source files from. The most general folder is first: where two prefixes match a path,
# GCC and cargo use the last one. MSVC uses the first one, so it gets the list in the opposite order.
set(conqueror_source_dirs "${conqueror_home_dir}" "${CMAKE_CURRENT_SOURCE_DIR}" "${conqueror_bare_dir}" "${CMAKE_BINARY_DIR}")
get_cmake_property(cache_names CACHE_VARIABLES)
foreach(name IN LISTS cache_names)      # fetched code that -DFETCHCONTENT_SOURCE_DIR_<NAME> takes from another folder
    if(name MATCHES "^FETCHCONTENT_SOURCE_DIR_")     # nested: CMake reads ${${name}} even when the match fails
        if(NOT "${${name}}" STREQUAL "")
            file(TO_CMAKE_PATH "${${name}}" dir)
            list(APPEND conqueror_source_dirs "${dir}")
        endif()
    endif()
endforeach()
list(REMOVE_ITEM conqueror_source_dirs "")
list(REMOVE_DUPLICATES conqueror_source_dirs)

set(conqueror_flag_dirs ${conqueror_source_dirs})
if(MSVC)
    list(REVERSE conqueror_flag_dirs)
endif()
foreach(dir IN LISTS conqueror_flag_dirs)
    if(MSVC)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${dir}/>")
    elseif(NOT dir STREQUAL "/")
        add_compile_options("-ffile-prefix-map=${dir}/=")
    endif()
endforeach()

# Writes <build>/cargo-<name>.toml and puts in <result> the start of a cargo command that uses it:
#     add_custom_command(... COMMAND ${result} build ...)
# The environment variables RUSTFLAGS and CARGO_ENCODED_RUSTFLAGS would replace the file, so the command removes them.
# FLAGS are more options for rustc. DIRS are more folders to remove from the paths.
function(conqueror_cargo_paths result name)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "" "FLAGS;DIRS")
    if(DEFINED ENV{CARGO_HOME})
        file(TO_CMAKE_PATH "$ENV{CARGO_HOME}" cargo_home)
    else()
        set(cargo_home "${conqueror_home_dir}/.cargo")
    endif()
    # rustc is beside cargo. Its sysroot has the sources of the standard library (the component rust-src).
    get_filename_component(cargo_bin "${CARGO}" DIRECTORY)
    find_program(RUSTC rustc HINTS "${cargo_bin}")
    set(sysroot "")
    if(RUSTC)
        execute_process(COMMAND "${RUSTC}" --print sysroot OUTPUT_VARIABLE sysroot OUTPUT_STRIP_TRAILING_WHITESPACE)
        file(TO_CMAKE_PATH "${sysroot}" sysroot)
    endif()

    set(flags ${arg_FLAGS})
    # from and to, the most general folder first
    set(folders "${conqueror_home_dir}" "home" "${cargo_home}" "cargo" "${sysroot}" "rust" "${CMAKE_SOURCE_DIR}" "conqueror")
    foreach(dir IN LISTS arg_DIRS)
        list(APPEND folders "${dir}" "deps")
    endforeach()
    while(folders)
        list(POP_FRONT folders from to)
        if(from)
            file(TO_NATIVE_PATH "${from}" from)
            list(APPEND flags "--remap-path-prefix=${from}=${to}")
        endif()
    endwhile()

    set(text "[target.'cfg(all())']\nrustflags = [\n")
    foreach(flag IN LISTS flags)
        string(REPLACE "\\" "\\\\" flag "${flag}")
        string(REPLACE "\"" "\\\"" flag "${flag}")
        string(APPEND text "  \"${flag}\",\n")
    endforeach()
    string(APPEND text "]\n")
    set(config "${CMAKE_BINARY_DIR}/cargo-${name}.toml")
    file(CONFIGURE OUTPUT "${config}" CONTENT "${text}" @ONLY)
    set(${result} "${CMAKE_COMMAND}" -E env --unset=RUSTFLAGS --unset=CARGO_ENCODED_RUSTFLAGS
        "${CARGO}" --config "${config}" PARENT_SCOPE)
endfunction()

# test_source_paths reads the programs that ship. Call this after the last program:
#     conqueror_source_paths_test(TARGETS <target>... FILES <path>...)
# A target that the build does not have is left out. Only a Release build ships: a Debug program has the path of its .pdb.
function(conqueror_source_paths_test)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "" "TARGETS;FILES")
    set(programs)
    foreach(target IN LISTS arg_TARGETS)
        if(TARGET ${target})
            list(APPEND programs $<TARGET_FILE:${target}>)
        endif()
    endforeach()
    list(APPEND programs ${arg_FILES})

    set(folders ${conqueror_source_dirs}
        "${CMAKE_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/remote" "${conqueror_bare_dir}/src" "${CMAKE_BINARY_DIR}/_deps"
        "${conqueror_home_dir}/.cargo" "${conqueror_home_dir}/.rustup")
    set(text "")
    string(LENGTH "${conqueror_home_dir}/" home_length)
    foreach(dir IN LISTS folders)
        string(APPEND text "${dir}/\n")
        # The same folder without the folder of the user: what is left when only that prefix was removed. A folder of
        # one name is too short to tell a path from other text.
        string(FIND "${dir}/" "${conqueror_home_dir}/" at)
        if(conqueror_home_dir AND at EQUAL 0)
            string(SUBSTRING "${dir}/" ${home_length} -1 rest)
            if(rest MATCHES "/.+/")
                string(APPEND text "${rest}\n")
            endif()
        endif()
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/source_paths.txt" CONTENT "${text}" @ONLY)

    add_executable(test_source_paths ${CMAKE_SOURCE_DIR}/tests/test_source_paths.c)
    target_compile_options(test_source_paths PRIVATE ${SPLORER_WARNINGS})
    get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(multi_config)
        add_test(NAME source_paths COMMAND test_source_paths "${CMAKE_BINARY_DIR}/source_paths.txt" ${programs}
                 CONFIGURATIONS Release)
    elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME source_paths COMMAND test_source_paths "${CMAKE_BINARY_DIR}/source_paths.txt" ${programs})
    endif()
endfunction()
