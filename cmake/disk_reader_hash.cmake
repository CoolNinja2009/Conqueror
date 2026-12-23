# Copies ConquerorDisk.exe from FROM to TO, and writes TO/reader_hash.c with its SHA-256 for ConquerorAdmin (cmake/disk_reader.cmake).
# With CHECK it writes nothing and compares the program in FROM with that file.
set(from "${FROM}/ConquerorDisk.exe")
if(NOT DEFINED CHECK)
    file(COPY_FILE "${from}" "${TO}/ConquerorDisk.exe")
    file(TOUCH_NOCREATE "${TO}/ConquerorDisk.exe")
    set(from "${TO}/ConquerorDisk.exe")
endif()
file(SHA256 "${from}" hash)
file(STRINGS "${from}" runtime REGEX "[Vv][Cc][Rr][Uu][Nn][Tt][Ii][Mm][Ee]140")
if(runtime)
    message(FATAL_ERROR "${from} needs vcruntime140.dll. Build it with the C runtime in the program.")
endif()
string(REGEX REPLACE "(..)" "0x\\1, " bytes "${hash}")
set(text "/* Made by cmake/disk_reader_hash.cmake. */
#include <stdint.h>
extern const uint8_t wd_reader_hash[32];
const uint8_t wd_reader_hash[32] = { ${bytes}};
")
if(DEFINED CHECK)
    file(READ "${CHECK}" old)
    if(NOT old STREQUAL text)
        message(FATAL_ERROR "The hash in ${CHECK} is not the hash of the program in ${FROM}")
    endif()
else()
    file(WRITE "${TO}/reader_hash.c" "${text}")
endif()
