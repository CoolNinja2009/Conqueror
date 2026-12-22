# Cover art from the internet for songs with no cover (src/covers.c, docs/superpowers/specs/2026-12-18-cover-art-design.md),
# included from CMakeLists.txt after cmake/vis.cmake.
#
# conq_covers: the JSON reader, the rules, the sources and the cache. No Bare code and no Windows headers; the HTTPS
# GET is in the platform layer (src/plat/win/http.c, WinHTTP). The player searches; Conqueror shows the cache in its
# file list and has the setting. The test covers sends no requests.

if(WIN32)
    target_link_libraries(conqueror_plat PUBLIC winhttp)
endif()

add_library(conq_covers STATIC src/json.c src/covers.c)
target_include_directories(conq_covers PUBLIC src)
target_compile_options(conq_covers PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_covers PUBLIC conqueror_plat)
add_dependencies(conq_covers check_plat)

target_link_libraries(ConquerorPlayer PRIVATE conq_covers)
target_link_libraries(Conqueror PRIVATE conq_covers)

add_executable(test_covers tests/test_covers.c)
target_compile_options(test_covers PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_covers PRIVATE conq_covers)
add_test(NAME covers COMMAND test_covers)
set_tests_properties(covers PROPERTIES TIMEOUT 60)
