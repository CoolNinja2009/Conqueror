# The compiler flags of the Linux build, for the code of Conqueror and for Bare.
#
# _GNU_SOURCE: the C11 mode of CMake (no extensions) hides the calls of Linux without it.
add_compile_definitions(_GNU_SOURCE _FILE_OFFSET_BITS=64)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Release, RelWithDebInfo or Debug" FORCE)
endif()
find_package(Threads REQUIRED)
option(CONQUEROR_MUSL "Build for a system with musl (Alpine Linux)" OFF)
if(CONQUEROR_MUSL)
    add_link_options(-Wl,-z,stack-size=8388608)     # the stack of each thread. The default of musl is 128 KB, and 7-Zip needs more
endif()
