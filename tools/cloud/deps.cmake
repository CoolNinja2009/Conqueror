# Takes the pinned archives of FetchContent from a folder, for a computer that cannot download all of them (a cloud session).
#   cmake -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=tools/cloud/deps.cmake -DCONQUEROR_ARCHIVES=<folder> ...
# The name of each file is the hash that URL_HASH gives. Thus a new version never gets an old archive: a hash that is not in
# the folder goes to the usual download. tools/cloud/deps.py fills the folder.
set(CONQUEROR_ARCHIVES "" CACHE PATH "Folder of archives with their hash as the name")

function(conqueror_local_archive out name)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "URL_HASH" "")
    set(${out} "" PARENT_SCOPE)
    if(NOT arg_URL_HASH MATCHES "^([A-Z0-9_]+)=([0-9a-fA-F]+)$")
        return()
    endif()
    set(kind ${CMAKE_MATCH_1})
    string(TOLOWER "${CMAKE_MATCH_2}" hash)
    set(archive "${CONQUEROR_ARCHIVES}/${hash}")
    if(NOT EXISTS "${archive}")
        message(STATUS "${name}: not in ${CONQUEROR_ARCHIVES}, so CMake downloads it")
        return()
    endif()
    set(dir "${CMAKE_BINARY_DIR}/_deps/archives/${hash}")
    if(NOT EXISTS "${dir}.done")
        file(${kind} "${archive}" found)
        if(NOT found STREQUAL hash)
            message(FATAL_ERROR "${archive} has the wrong hash: ${found}")
        endif()
        file(REMOVE_RECURSE "${dir}")
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${dir}")
        file(TOUCH "${dir}.done")
    endif()
    # FetchContent removes the one top folder of an archive
    file(GLOB top "${dir}/*")
    list(LENGTH top count)
    if(count EQUAL 1 AND IS_DIRECTORY "${top}")
        set(dir "${top}")
    endif()
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# A macro, because FetchContent reads the variable in the scope of the caller. The variable is not in the cache, so each
# configure compares the hash again.
macro(conqueror_dependency method name)
    conqueror_local_archive(conqueror_archive_dir ${name} ${ARGN})
    if(conqueror_archive_dir)
        string(TOUPPER ${name} conqueror_archive_name)
        set(FETCHCONTENT_SOURCE_DIR_${conqueror_archive_name} "${conqueror_archive_dir}")
    endif()
endmacro()

if(CONQUEROR_ARCHIVES)
    cmake_language(SET_DEPENDENCY_PROVIDER conqueror_dependency SUPPORTED_METHODS FETCHCONTENT_MAKEAVAILABLE_SERIAL)
endif()
