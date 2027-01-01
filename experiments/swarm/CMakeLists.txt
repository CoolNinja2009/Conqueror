# Swarm: a test program with a large system of particles that hears a song (README.md). It is not a part of Conqueror or of its player, so it has its
# own project:
#     cmake -S experiments/swarm -B build-swarm -G "Visual Studio 17 2022" -A x64 -DBARE_DIR=<Bare>
#     cmake --build build-swarm --config Release --target swarm
cmake_minimum_required(VERSION 3.24)
project(Swarm C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(BARE_DIR "${ROOT}/../Bare" CACHE PATH "Path to the Bare framework")
add_subdirectory(${BARE_DIR} bare)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if(NOT WIN32)
    message(FATAL_ERROR "Swarm is for Windows now.")
endif()
add_compile_definitions(_CRT_SECURE_NO_WARNINGS UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
add_compile_options(/W4 /utf-8 /we4013)

# What Swarm takes from Conqueror: the platform layer, the analysis of the sound, and the start of ffmpeg.
file(GLOB plat ${ROOT}/src/plat/win/*.c)
list(FILTER plat EXCLUDE REGEX "/dialogs\\.c$")     # it needs the version of Conqueror
add_library(swarm_core STATIC ${plat} ${ROOT}/src/play/vis_dsp.c ${ROOT}/src/play/vis_opts.c ${ROOT}/src/play/vis_feed.c ${ROOT}/src/runout.c song.c settings.c)
target_include_directories(swarm_core PUBLIC ${ROOT}/src/plat ${ROOT}/src/play ${ROOT}/src)
target_link_libraries(swarm_core PUBLIC shlwapi shell32 ole32 oleaut32 uuid advapi32 bcrypt windowscodecs gdi32 user32 comctl32 uxtheme dwmapi propsys
    cldapi cfgmgr32 wbemuuid virtdisk netapi32 wofutil taskschd)

# The shapes are pure C: a test makes all of them without a window.
add_library(swarm_shapes STATIC shapes.c shapes_math.c shapes_life.c shapes_things.c shapes_own.c)
target_link_libraries(swarm_shapes PUBLIC swarm_core)
target_compile_options(swarm_shapes PRIVATE /wd4244 /wd4305)    # tables of float with whole numbers

add_executable(swarm swarm.c show.c swarm_gpu.c panel.c)
set_target_properties(swarm PROPERTIES OUTPUT_NAME Swarm)
target_link_libraries(swarm PRIVATE swarm_shapes swarm_core bare SDL3::SDL3-static)
bare_add_shaders(swarm OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/generated/swarm_shaders.h SOURCES
    shaders/swarm_clear.glsl shaders/swarm_move.glsl shaders/swarm_gas.glsl shaders/swarm_points.glsl
    shaders/swarm_fog.glsl shaders/swarm_down.glsl shaders/swarm_up.glsl shaders/swarm_final.glsl)

enable_testing()
add_executable(test_swarm_song test_song.c)
target_include_directories(test_swarm_song PRIVATE ${ROOT}/tests)
target_link_libraries(test_swarm_song PRIVATE swarm_core)
add_test(NAME swarm_song COMMAND test_swarm_song)
add_executable(test_swarm_settings test_settings.c)
target_include_directories(test_swarm_settings PRIVATE ${ROOT}/tests)
target_link_libraries(test_swarm_settings PRIVATE swarm_core)
add_test(NAME swarm_settings COMMAND test_swarm_settings)
add_executable(test_swarm_shapes test_shapes.c)
target_link_libraries(test_swarm_shapes PRIVATE swarm_shapes)
add_test(NAME swarm_shapes COMMAND test_swarm_shapes)
add_executable(test_swarm_own test_own.c)
target_include_directories(test_swarm_own PRIVATE ${ROOT}/tests)
target_link_libraries(test_swarm_own PRIVATE swarm_shapes)
add_test(NAME swarm_own COMMAND test_swarm_own)
