# The test files on Linux. They make paths with "\\\\", so each one is copied into the build folder with "/" in its place. The rest
# of the file, and the numbers of its lines, stay the same. A test whose text is not a path uses #ifdef _WIN32, or has the
# comment "test-text: as it is" in the first 20 lines, and then nothing changes.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
function(conqueror_test_source name out)
    set(from ${CMAKE_CURRENT_SOURCE_DIR}/tests/${name}.c)
    set(to ${CMAKE_BINARY_DIR}/tests/${name}.c)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${from})
    execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/linux/test_source.py ${from} ${to} COMMAND_ERROR_IS_FATAL ANY)
    set(${out} ${to} PARENT_SCOPE)
endfunction()
# The same for a test that a shared .cmake file made.
function(conqueror_test_convert)
    foreach(name ${ARGN})
        conqueror_test_source(${name} source)
        set_property(TARGET ${name} PROPERTY SOURCES ${source})
        target_include_directories(${name} PRIVATE tests tests/posix)
        target_compile_options(${name} PRIVATE -Wno-format)
    endforeach()
endfunction()
