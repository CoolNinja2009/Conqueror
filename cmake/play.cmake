# The parts of Conqueror Player that need no window and no mpv (src/play), and their tests. CMakeLists.txt and cmake/linux.cmake include this
# file after cmake/covers.cmake.
#
# conq_play: playlists, shuffle and the other rules. No Bare code, no Windows headers.

add_library(conq_play STATIC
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
    src/play/lyricjob.c
    src/play/pages.c
    src/play/panel.c
    src/play/queue.c
    src/play/sound.c
    src/play/store.c
    src/play/tagjob.c
    src/play/tagread.c
)
target_link_libraries(ConquerorPlayer PRIVATE conq_play)
target_sources(Conqueror PRIVATE src/covergen_ui.c)

foreach(name plist shuffle tagfind tagwrite covergen lyrics soundrule store ytcover toolfind taste)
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
# bench_shuffle <player-log.txt>: are the new rules of the shuffle better than the old ones for this listener? By hand.
add_executable(bench_shuffle EXCLUDE_FROM_ALL tests/bench_shuffle.c src/play/store.c)
target_compile_options(bench_shuffle PRIVATE ${SPLORER_WARNINGS})
target_include_directories(bench_shuffle PRIVATE ${BARE_DIR}/include)
target_link_libraries(bench_shuffle PRIVATE conq_play)
target_include_directories(test_store PRIVATE ${BARE_DIR}/include)
