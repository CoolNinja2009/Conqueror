# The archive engine on Linux: 7z.so of 7-Zip, the engine (src/arc/) and its worker ConquerorArc. linux.cmake includes this file.
#
# 7-Zip 26.06 (LGPL 2.1 or later, with the unRAR restriction and BSD parts), unchanged, with its own makefile for GCC.
option(SPLORER_ARCHIVES "Build the 7-Zip archive engine" ON)
if(NOT SPLORER_ARCHIVES)
    return()
endif()
enable_language(CXX)
FetchContent_Declare(sevenzip
    URL https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.tar.xz
    URL_HASH SHA256=a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(sevenzip)
find_program(CONQUEROR_MAKE NAMES gmake make REQUIRED)
set(sz_so ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/7z.so)
set(sz_out ${CMAKE_BINARY_DIR}/7zip)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(sz_mak ../../cmpl_gcc_arm64.mak)
else()
    set(sz_mak ../../cmpl_gcc_x64.mak)
endif()
include(ProcessorCount)
ProcessorCount(sz_jobs)
# The assembler files need a MASM assembler, which few systems have. The C code of the same functions uses the CPU
# instructions for AES, SHA and CRC too.
add_custom_command(OUTPUT ${sz_so}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${sz_out} ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
    COMMAND ${CMAKE_COMMAND} -E env --unset=MAKEFLAGS ${CONQUEROR_MAKE} -s -j${sz_jobs} -C ${sevenzip_SOURCE_DIR}/CPP/7zip/Bundles/Format7zF
            -f ${sz_mak} O=${sz_out} USE_ASM= "CFLAGS_WARN_WALL=-Wall" CC=${CMAKE_C_COMPILER} CXX=${CMAKE_CXX_COMPILER} > ${CMAKE_BINARY_DIR}/7zip.log 2>&1
    COMMAND ${CMAKE_COMMAND} -E copy ${sz_out}/7z.so ${sz_so}
    COMMENT "Building 7z.so (7-Zip 26.06, Format7zF)" VERBATIM)
add_custom_target(sevenzip_so ALL DEPENDS ${sz_so})

add_library(conq_arcengine STATIC src/plat/win/arc7/adapter.cpp src/arc/engine.c ${sevenzip_SOURCE_DIR}/CPP/Common/MyWindows.cpp)
target_compile_options(conq_arcengine PRIVATE $<$<COMPILE_LANGUAGE:C>:${SPLORER_WARNINGS}>)
set_source_files_properties(src/plat/win/arc7/adapter.cpp PROPERTIES INCLUDE_DIRECTORIES "${sevenzip_SOURCE_DIR}/CPP")
set_source_files_properties(${sevenzip_SOURCE_DIR}/CPP/Common/MyWindows.cpp PROPERTIES INCLUDE_DIRECTORIES "${sevenzip_SOURCE_DIR}/CPP/Common;${sevenzip_SOURCE_DIR}/CPP/7zip/Bundles/Format7zF")
target_link_libraries(conq_arcengine PUBLIC splorer_core)
target_link_options(conq_arcengine PUBLIC -static-libstdc++ -static-libgcc)

conqueror_test_source(test_arcengine source)
add_executable(test_arcengine ${source})
target_include_directories(test_arcengine PRIVATE tests tests/posix)
target_compile_options(test_arcengine PRIVATE ${SPLORER_WARNINGS} -Wno-format)
target_link_libraries(test_arcengine PRIVATE conq_arcengine)
add_dependencies(test_arcengine sevenzip_so)
add_test(NAME arcengine COMMAND test_arcengine ${sz_so})
set_tests_properties(arcengine PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arclinks tests/posix/test_arclinks.c)
target_include_directories(test_arclinks PRIVATE tests tests/posix src/plat/posix src/plat/linux)
target_compile_options(test_arclinks PRIVATE ${SPLORER_WARNINGS} -Wno-format)
target_link_libraries(test_arclinks PRIVATE conq_arcengine)
add_dependencies(test_arclinks sevenzip_so)
add_test(NAME arclinks COMMAND test_arclinks ${sz_so})

add_executable(ConquerorArc src/arc/worker.c)
target_compile_options(ConquerorArc PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorArc PRIVATE conq_arcengine)
add_dependencies(ConquerorArc sevenzip_so)
add_dependencies(Conqueror ConquerorArc)
