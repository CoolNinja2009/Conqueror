# The parts of Conqueror Player that need no window and no mpv (src/play), and their tests. CMakeLists.txt and cmake/linux.cmake include this
# file after cmake/covers.cmake.
#
# conq_play: playlists, shuffle and the other rules. No Bare code, no Windows headers.

add_library(conq_play STATIC
    src/acoustid.c
    src/libname.c
    src/tagfind.c
    src/tagwrite.c
    src/play/lyrics.c
    src/play/plist.c
    src/play/shuffle.c
    src/play/soundrule.c
    src/play/taste.c
)
target_include_directories(conq_play PUBLIC src src/play)
# The key of this application for AcoustID (names from the sound). The owner makes it on https://acoustid.org/new-application. Without a key the
# player shows and sends nothing of this. Never write the key into a file of the repository.
set(CONQUEROR_ACOUSTID_KEY "$ENV{CONQUEROR_ACOUSTID_KEY}" CACHE STRING "Application key for AcoustID, empty: no names from the sound")
if(CONQUEROR_ACOUSTID_KEY)
    set_property(SOURCE src/acoustid.c APPEND PROPERTY COMPILE_DEFINITIONS "CONQUEROR_ACOUSTID_KEY=\"${CONQUEROR_ACOUSTID_KEY}\"")
endif()
target_compile_options(conq_play PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_play PUBLIC conq_covers conqueror_plat)
if(NOT MSVC)
    target_link_libraries(conq_play PUBLIC m)
endif()
add_dependencies(conq_play check_plat)
target_sources(ConquerorPlayer PRIVATE
    src/covergen_ui.c
    src/textfonts.c
    src/play/art.c
    src/play/artjob.c
    src/play/details.c
    src/play/kit.c
    src/play/loud.c
    src/play/lyricfind.c
    src/play/lyricjob.c
    src/play/lyricmany.c
    src/play/pages.c
    src/play/panel.c
    src/play/queue.c
    src/play/sound.c
    src/play/soundid.c
    src/play/store.c
    src/play/tagjob.c
    src/play/tagread.c
    src/play/vis_export.c
)
target_link_libraries(ConquerorPlayer PRIVATE conq_play)
if(TARGET conq_swarm)
    target_link_libraries(conq_swarm PUBLIC conq_covers)     # runout.c
endif()
target_sources(Conqueror PRIVATE src/covergen_ui.c)

foreach(name plist shuffle tagfind tagwrite covergen lyrics soundrule store ytcover toolfind taste acoustid soundid lyricfind)
    set(source tests/test_${name}.c)
    if(NOT WIN32)
        conqueror_test_source(test_${name} source)
    endif()
    add_executable(test_${name} ${source})
    target_compile_options(test_${name} PRIVATE ${SPLORER_WARNINGS})
    if(NOT WIN32)
        target_include_directories(test_${name} PRIVATE tests tests/posix)
        target_compile_options(test_${name} PRIVATE -Wno-format)
    endif()
    target_link_libraries(test_${name} PRIVATE conq_play)
    add_test(NAME ${name} COMMAND test_${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endforeach()
target_sources(test_store PRIVATE src/play/store.c)
target_sources(test_soundid PRIVATE src/play/soundid.c src/play/store.c)
target_include_directories(test_soundid PRIVATE ${BARE_DIR}/include)
# test_lyricfind has a small web server, and tests/ytdlp_stub.c in the place of yt-dlp.
target_sources(test_lyricfind PRIVATE src/play/lyricfind.c src/play/store.c)
target_include_directories(test_lyricfind PRIVATE ${BARE_DIR}/include)
if(WIN32)
    target_link_libraries(test_lyricfind PRIVATE ws2_32)
endif()
add_dependencies(test_lyricfind ytdlp_stub)
# bench_shuffle <player-log.txt>: are the new rules of the shuffle better than the old ones for this listener? By hand.
add_executable(bench_shuffle EXCLUDE_FROM_ALL tests/bench_shuffle.c src/play/store.c)
target_compile_options(bench_shuffle PRIVATE ${SPLORER_WARNINGS})
target_include_directories(bench_shuffle PRIVATE ${BARE_DIR}/include)
target_link_libraries(bench_shuffle PRIVATE conq_play)
target_include_directories(test_store PRIVATE ${BARE_DIR}/include)
