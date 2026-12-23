# conqueror_zip: miniz for splorer_core (src/seedsrc.c reads ZIP archives as a stream). ConquerorDoc compiles its own smaller part
# of the same source. CMakeLists.txt includes this file for each system.
FetchContent_Declare(doczip
    URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.0
    URL_HASH SHA256=09569fc19d060ac9f5999ba9356728c2494ebe6a24ac0eb0a6b6ae3d396cfea6
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(doczip)
file(WRITE "${doczip_BINARY_DIR}/miniz_export.h" "#define MINIZ_EXPORT\n")
add_library(conqueror_zip STATIC ${doczip_SOURCE_DIR}/miniz.c ${doczip_SOURCE_DIR}/miniz_zip.c ${doczip_SOURCE_DIR}/miniz_tinfl.c
    ${doczip_SOURCE_DIR}/miniz_tdef.c)
target_compile_definitions(conqueror_zip PUBLIC MINIZ_NO_STDIO)
target_include_directories(conqueror_zip PUBLIC ${doczip_SOURCE_DIR} ${doczip_BINARY_DIR})
