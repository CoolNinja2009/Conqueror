# The visualiser of Conqueror Player for audio-only files (docs/plans/m4-audio-visualiser.md), included from
# CMakeLists.txt after the ConquerorPlayer target.
#
# conq_vis: the analysis (vis_dsp.c), the sample reader (vis_feed.c) and the options (vis_opts.c). It has no Bare
# code and no Windows headers, and it links conqueror_plat only. The test vis needs no ffmpeg. The test vis_ffmpeg
# makes its fixtures with the ffmpeg that vis_find_ffmpeg finds, and returns 77 (skipped) when it finds none.

add_library(conq_vis STATIC
    src/play/vis_dsp.c
    src/play/vis_feed.c
    src/play/vis_opts.c
)
target_include_directories(conq_vis PUBLIC src/play)
target_compile_options(conq_vis PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_vis PUBLIC conqueror_plat)
if(NOT MSVC)
    target_link_libraries(conq_vis PUBLIC m)
endif()
add_dependencies(conq_vis check_plat)

# conq_vis_script: the visualisers of other people (docs/plans/m34-visualizer-framework.md). No Bare code.
add_library(conq_vis_script STATIC src/play/vis_script.c)
target_compile_options(conq_vis_script PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_vis_script PUBLIC conq_vis lua54)
add_executable(test_vis_script tests/test_vis_script.c)
target_compile_options(test_vis_script PRIVATE ${SPLORER_WARNINGS})
target_compile_definitions(test_vis_script PRIVATE "VISUALIZERS=\"${CMAKE_CURRENT_SOURCE_DIR}/visualizers\"")
target_link_libraries(test_vis_script PRIVATE conq_vis_script)
add_test(NAME vis_script COMMAND test_vis_script)
set_tests_properties(vis_script PROPERTIES TIMEOUT 120)

# The built-in visualisers go into the program, as the themes (cmake/themes.cmake).
# A folder in visualizers/ is a folder in the library of the player.
file(GLOB_RECURSE CONQUEROR_VISUALIZERS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/visualizers/*.cqvis")
list(SORT CONQUEROR_VISUALIZERS)
set(_out "/* Made by cmake/vis.cmake from visualizers/. */\n")
set(_list "")
foreach(_file IN LISTS CONQUEROR_VISUALIZERS)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_file}")
    get_filename_component(_name "${_file}" NAME_WE)
    get_filename_component(_folder "${_file}" DIRECTORY)
    get_filename_component(_folder "${_folder}" NAME)
    if(_folder STREQUAL "visualizers")
        set(_folder "Shapes")
    endif()
    file(READ "${_file}" _hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1," _bytes "${_hex}")
    string(APPEND _out "static const char visualizer_${_name}[] = { ${_bytes} 0 };\n")
    string(APPEND _list "    { \"${_name}\", \"${_folder}\", visualizer_${_name}, sizeof visualizer_${_name} - 1 },\n")
endforeach()
string(APPEND _out "static const struct { const char *id, *folder, *text; size_t len; } builtin_visualizers[] = {\n${_list}};\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/generated/visualizers_builtin.h" CONTENT "${_out}")

add_executable(test_vis tests/test_vis.c)
target_compile_options(test_vis PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vis PRIVATE conq_vis)
add_test(NAME vis COMMAND test_vis)
set_tests_properties(vis PROPERTIES TIMEOUT 120)

add_executable(test_vis_ffmpeg tests/test_vis_ffmpeg.c)
target_compile_options(test_vis_ffmpeg PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(test_vis_ffmpeg PRIVATE conq_vis)
add_test(NAME vis_ffmpeg COMMAND test_vis_ffmpeg)
set_tests_properties(vis_ffmpeg PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)

# conq_vis_draw: the renderers (Bare). The shaders are compiled into src/play/generated/vis_shaders.h when glslc and
# shadercross are there. Commit that header: a machine without these tools uses it.
add_library(conq_vis_draw STATIC
    src/play/vis_ascii.c
    src/play/vis_particles.c
    src/play/vis_phonk.c
    src/play/vis_face_load.c
    src/play/vis_custom.c
)
target_compile_options(conq_vis_draw PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_vis_draw PUBLIC conq_vis conq_vis_script bare)
bare_add_shaders(conq_vis_draw OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/src/play/generated/vis_shaders.h SOURCES
    src/play/shaders/vis_glow.glsl
    src/play/shaders/vis_bg.glsl
    src/play/shaders/vis_particles.glsl
    src/play/shaders/vis_ring.glsl
    src/play/shaders/vis_disc.glsl
    src/play/shaders/vis_bloom.glsl
    src/play/shaders/vis_blur.glsl
    src/play/shaders/vis_post.glsl
    src/play/shaders/vis_skull.glsl
    src/play/shaders/vis_field.glsl
    src/play/shaders/vis_phonk.glsl
    src/play/shaders/vis_zoom.glsl
    src/play/shaders/vis_shape.glsl
    src/play/shaders/vis_trail.glsl
    src/play/shaders/vis_ball.glsl
)

# Swarm (experiments/swarm): the particles in 3D. The test program has its own project, and the player takes the same files. Windows only for now.
if(WIN32)
    set(SWARM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/experiments/swarm)
    add_library(conq_swarm STATIC ${SWARM_DIR}/show.c ${SWARM_DIR}/panel.c ${SWARM_DIR}/settings.c ${SWARM_DIR}/song.c ${SWARM_DIR}/swarm_gpu.c
        ${SWARM_DIR}/shapes.c ${SWARM_DIR}/shapes_math.c ${SWARM_DIR}/shapes_life.c ${SWARM_DIR}/shapes_things.c ${SWARM_DIR}/shapes_own.c)
    target_compile_options(conq_swarm PRIVATE ${SPLORER_WARNINGS} /wd4244 /wd4305)    # tables of float with whole numbers
    target_include_directories(conq_swarm PRIVATE ${SWARM_DIR}/generated)
    target_link_libraries(conq_swarm PUBLIC conq_vis bare SDL3::SDL3-static)
    target_sources(ConquerorPlayer PRIVATE src/play/vis_swarm.c)
    target_compile_definitions(ConquerorPlayer PRIVATE CONQUEROR_SWARM)
    target_link_libraries(ConquerorPlayer PRIVATE conq_swarm)
endif()

# The controller (vis.c) and the tab (vis_ui.c) are parts of the player.
target_sources(ConquerorPlayer PRIVATE src/play/vis.c src/play/vis_ui.c src/play/vis_face.c src/play/vis_list.c)
target_include_directories(ConquerorPlayer PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(ConquerorPlayer PRIVATE conq_vis conq_vis_draw)

# The built-in pictures of the Phonk style, in the folder "visualizer" next to the player (vis_face.c). A picture that is
# not there is left out.
set(conqueror_vis_pictures "")
foreach(name face figure skull-wall skull-pile)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/visualizer/${name}.jpg")
        list(APPEND conqueror_vis_pictures "${CMAKE_CURRENT_SOURCE_DIR}/res/visualizer/${name}.jpg")
    endif()
endforeach()
if(conqueror_vis_pictures)
    add_custom_command(TARGET ConquerorPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ConquerorPlayer>/visualizer
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${conqueror_vis_pictures} $<TARGET_FILE_DIR:ConquerorPlayer>/visualizer
        VERBATIM)
endif()

# vis_demo <file> [key=value ...]: the visualiser of a file in a Bare window, on Bare's clock, with no mpv. With
# BARE_CAPTURE or BARE_RECORD it gives the same picture on each run. A tool for the checks: not built by default and
# not installed.
add_executable(vis_demo EXCLUDE_FROM_ALL tools/vis_demo.c)
target_compile_options(vis_demo PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(vis_demo PRIVATE conq_vis_draw)
