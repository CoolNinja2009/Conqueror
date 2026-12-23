# Copies partmove.exe and ssdclone.exe from FROM to TO, and writes TO/disks_hashes.c with the SHA-256 of the copies for
# ConquerorAdmin (cmake/disks.cmake). With CHECK it writes nothing and compares the programs in FROM with that file.
foreach(name partmove ssdclone)
    set(from "${FROM}/${name}.exe")
    if(NOT DEFINED CHECK)
        file(COPY_FILE "${from}" "${TO}/${name}.exe")
        file(TOUCH_NOCREATE "${TO}/${name}.exe")
        set(from "${TO}/${name}.exe")
    endif()
    file(SHA256 "${from}" hash)
    # The folder of Conqueror must give no DLL to a program with administrator rights.
    file(STRINGS "${from}" runtime REGEX "[Vv][Cc][Rr][Uu][Nn][Tt][Ii][Mm][Ee]140")
    if(runtime)
        message(FATAL_ERROR "${from} needs vcruntime140.dll. Build it with the C runtime in the program.")
    endif()
    string(REGEX REPLACE "(..)" "0x\\1, " ${name} "${hash}")
endforeach()
set(text "/* Made by cmake/disks_hashes.cmake. */
#include \"plat/win/disks_engine.h\"
const WdHashes wd_engine_hashes = { { ${partmove}}, { ${ssdclone}} };
")
if(DEFINED CHECK)
    file(READ "${CHECK}" old)
    if(NOT old STREQUAL text)
        message(FATAL_ERROR "The hashes in ${CHECK} are not the hashes of the programs in ${FROM}")
    endif()
else()
    file(WRITE "${TO}/disks_hashes.c" "${text}")
endif()
