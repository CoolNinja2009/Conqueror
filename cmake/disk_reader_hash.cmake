# Copies the programs of the crate disk/ from FROM to TO, and writes TO/reader_hash.c with their SHA-256 for ConquerorAdmin
# (cmake/disk_reader.cmake). With CHECK it writes nothing and compares the programs in FROM with that file.
set(text "/* Made by cmake/disk_reader_hash.cmake. */
#include <stdint.h>
")
foreach(pair "ConquerorDisk:wd_reader_hash" "ConquerorDiskWrite:wd_writer_hash")
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 name)
    list(GET pair 1 symbol)
    set(from "${FROM}/${name}.exe")
    if(NOT DEFINED CHECK)
        file(COPY_FILE "${from}" "${TO}/${name}.exe")
        file(TOUCH_NOCREATE "${TO}/${name}.exe")
        set(from "${TO}/${name}.exe")
    endif()
    file(SHA256 "${from}" hash)
    file(STRINGS "${from}" runtime REGEX "[Vv][Cc][Rr][Uu][Nn][Tt][Ii][Mm][Ee]140")
    if(runtime)
        message(FATAL_ERROR "${from} needs vcruntime140.dll. Build it with the C runtime in the program.")
    endif()
    string(REGEX REPLACE "(..)" "0x\\1, " bytes "${hash}")
    string(APPEND text "extern const uint8_t ${symbol}[32];
const uint8_t ${symbol}[32] = { ${bytes}};
")
endforeach()
if(DEFINED CHECK)
    file(READ "${CHECK}" old)
    if(NOT old STREQUAL text)
        message(FATAL_ERROR "The hashes in ${CHECK} are not the hashes of the programs in ${FROM}")
    endif()
else()
    file(WRITE "${TO}/reader_hash.c" "${text}")
endif()
