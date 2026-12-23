# The platform layer on Linux: the libraries of src/plat/posix/ and src/plat/linux/. The programs link only the C library
# and what is built in. The other libraries of the desktop (libcurl, D-Bus, Fontconfig, libsecret) are loaded at run time
# when they are there, so that one package starts on all systems.
target_link_libraries(conqueror_plat PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})
# The Microsoft C functions of the shared code come from this header (its comment has the rules).
set(conqueror_compat -include ${CMAKE_CURRENT_SOURCE_DIR}/src/plat/plat_compat.h)
target_compile_options(conqueror_plat PUBLIC ${conqueror_compat})

# The disk manager (disks_session.c, disks_admin.c) reads JSON lines. ConquerorOpen links only this library, so the reader is here too.
target_sources(conqueror_plat PRIVATE src/json.c)

# stb (pictures) is the copy that Bare uses.
FetchContent_GetProperties(stb)
target_include_directories(conqueror_plat SYSTEM PRIVATE ${stb_SOURCE_DIR})
# image.c and typeicon.c do work for each pixel, so they are fast in a Debug build too
set_source_files_properties(src/plat/linux/image.c src/plat/linux/typeicon.c PROPERTIES COMPILE_OPTIONS -O2)

# mbedTLS (Apache-2.0 or GPL-2.0-or-later): the signatures of plugins. Only the crypto library, built in.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
    URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(mbedtls)
target_link_libraries(conqueror_plat PRIVATE mbedcrypto)
configure_file(${mbedtls_SOURCE_DIR}/LICENSE ${CMAKE_BINARY_DIR}/notices/mbedtls.txt COPYONLY)

# The data in the program (src/app.rc on Windows): appdata.c takes the files with .incbin.
set(conqueror_data_defs)
macro(conqueror_data name file)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/${file}")
        list(APPEND conqueror_data_defs "${name}=\"${CMAKE_CURRENT_SOURCE_DIR}/res/${file}\"")
        set_property(SOURCE src/plat/linux/appdata.c APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/${file}")
    endif()
endmacro()
set_property(SOURCE src/plat/linux/font.c APPEND PROPERTY COMPILE_DEFINITIONS "CONQUEROR_ICON_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/res/icons-linux.ttf\"")
set_property(SOURCE src/plat/linux/font.c APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/icons-linux.ttf")
conqueror_data(CONQUEROR_ICON_PACK icons.pack)
conqueror_data(CONQUEROR_BRAND brand.png)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-amber.png" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/brand-teal.png")
    conqueror_data(CONQUEROR_BRAND_AMBER brand-amber.png)
    conqueror_data(CONQUEROR_BRAND_TEAL brand-teal.png)
endif()
conqueror_data(CONQUEROR_ICON_PNG icon/graphite.png)
conqueror_data(CONQUEROR_ICON_AMBER_PNG icon/amber.png)
conqueror_data(CONQUEROR_ICON_TEAL_PNG icon/teal.png)
set_property(SOURCE src/plat/linux/appdata.c APPEND PROPERTY COMPILE_DEFINITIONS ${conqueror_data_defs})

# The part with the window (src/plat/sdl/). Only the programs with a window link it.
file(GLOB conqueror_sdl_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/plat/sdl/*.c)
add_library(conqueror_sdl STATIC ${conqueror_sdl_sources})
target_compile_options(conqueror_sdl PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conqueror_sdl PUBLIC conqueror_plat bare SDL3::SDL3)
