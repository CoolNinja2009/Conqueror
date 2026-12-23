# A build without developer tools must not have the variables that put a test program in the place of the disk engine:
# any normal process could set them for Conqueror (src/disks_job.c, src/plat/win/disks_*.c).
foreach(file IN LISTS FILES)
    file(STRINGS "${file}" found ENCODING UTF-16LE REGEX "CONQUEROR_DISKS_")
    if(found)
        message(FATAL_ERROR "${file} reads a test variable: ${found}")
    endif()
endforeach()
