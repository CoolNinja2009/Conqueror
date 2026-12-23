# ConquerorInstant: the program that does the copies of instant files (src/instant_helper.c). It lives on when Conqueror
# closes. The design is docs/plans/m22-instant-files.md. Windows includes this file from CMakeLists.txt, and Linux from
# cmake/linux.cmake, after the tests.
add_executable(ConquerorInstant WIN32 src/instant_helper.c)
target_compile_options(ConquerorInstant PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(ConquerorInstant PRIVATE splorer_core)
add_dependencies(Conqueror ConquerorInstant)
if(WIN32)
    target_link_options(ConquerorInstant PRIVATE /ENTRY:mainCRTStartup)   # instant_helper.c has main
    if(COMMAND conqueror_version_info)     # version data of the programs, from milestone 20
        conqueror_version_info(ConquerorInstant "Conqueror instant copy")
    endif()
    install(TARGETS ConquerorInstant RUNTIME DESTINATION . COMPONENT app)
else()
    conqueror_test_source(test_instant source)
    add_executable(test_instant ${source})
    add_executable(test_instant_fs tests/posix/test_instant_fs.c)      # the FUSE file system, without the engine
    foreach(name instant instant_fs)
        target_include_directories(test_${name} PRIVATE tests tests/posix src/plat/posix src/plat/linux)
        target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS} -Wno-format)
        target_link_libraries(test_${name} PRIVATE splorer_core)
        add_test(NAME ${name} COMMAND test_${name})
        set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    endforeach()
endif()
