# Signs Conqueror's own programs in CPack's staging folder before NSIS packs them. CPack runs this script
# (CPACK_PRE_BUILD_SCRIPTS) only when SPLORER_SIGN_SHA1 is set; see cmake/packaging.cmake.
# partmove.exe, ssdclone.exe, ConquerorDisk.exe and ConquerorDiskWrite.exe are not in the list: ConquerorAdmin.exe compares their SHA-256 with the value of the
# build before it starts them, and a signature changes the file.
file(GLOB dialog_dlls RELATIVE "${CPACK_TEMPORARY_INSTALL_DIRECTORY}" "${CPACK_TEMPORARY_INSTALL_DIRECTORY}/ConquerorDialog*.dll")
foreach(name ${dialog_dlls} ConquerorAdmin.exe Conqueror.exe ConquerorArc.exe ConquerorInstant.exe ConquerorSeeds.exe ConquerorDoc.exe ConquerorVLC.exe ConquerorOpen.exe
        ConquerorRemote.exe ravager.exe player/ConquerorPlayer.exe)
    set(file "${CPACK_TEMPORARY_INSTALL_DIRECTORY}/${name}")
    if(NOT EXISTS "${file}")
        continue()
    endif()
    message(STATUS "Signing ${name}")
    execute_process(COMMAND "${CPACK_SPLORER_SIGNTOOL}" sign /sha1 "${CPACK_SPLORER_SIGN_SHA1}" /fd sha256
                            /tr "${CPACK_SPLORER_SIGN_TIMESTAMP}" /td sha256 "${file}"
                    RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "signtool couldn't sign ${name}. Check that the certificate with thumbprint "
                            "${CPACK_SPLORER_SIGN_SHA1} is in the certificate store and has its private key.")
    endif()
endforeach()
