# Cover art from the internet for songs with no cover (src/covers.c),
# included from CMakeLists.txt after cmake/vis.cmake.
#
# conq_covers: the JSON reader, the rules, the sources and the cache. No Bare code and no Windows headers; the HTTPS
# GET is in the platform layer (src/plat/win/http.c, WinHTTP). The player searches; Conqueror shows the cache in its
# file list and has the setting. The test covers sends no requests.

if(WIN32)
    target_link_libraries(conqueror_plat PUBLIC winhttp)
endif()

add_library(conq_covers STATIC src/json.c src/webget.c src/covergen.c src/covers.c src/ytcover.c src/toolfind.c src/runout.c)
target_include_directories(conq_covers PUBLIC src)
target_compile_options(conq_covers PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_covers PUBLIC conq_vis conqueror_plat)
add_dependencies(conq_covers check_plat)

target_link_libraries(ConquerorPlayer PRIVATE conq_covers)
target_link_libraries(Conqueror PRIVATE conq_covers)

add_executable(test_covers tests/test_covers.c)
target_compile_options(test_covers PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_covers PRIVATE conq_covers)
add_test(NAME covers COMMAND test_covers)
# tests/ytdlp_stub.c is a program in the place of yt-dlp for test_covers and tools/test_player.py. It has no network.
add_executable(ytdlp_stub tests/ytdlp_stub.c)
target_compile_options(ytdlp_stub PRIVATE ${SPLORER_WARNINGS})
add_dependencies(test_covers ytdlp_stub)
set_tests_properties(covers PROPERTIES TIMEOUT 60)
