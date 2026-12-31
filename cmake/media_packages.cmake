# The packages of ffmpeg and libmpv that an installed Conqueror downloads (docs/plans/m33-small-setup.md). This is the only list of them:
# the build puts it into Conqueror.exe (src/mediapack.h), and tools/ci/check_media.py compares it with the files that are online.
#
# For a new version of a tool:
#   1. Change its source (cmake/vedit.cmake for ffmpeg, .github/pins.env for libmpv) and the texts in third_party/<name>.
#   2. Run the workflow Media. It makes a draft with the package and prints the entry for this file.
#   3. Publish the draft, and put the entry here in place of the old one. Never change or delete a public package: older versions of
#      Conqueror need it.
set(media_entries "")
set(media_files "")
set(media_count 0)

function(media_bytes sha256 out)                       # "ab12..." -> "0xab,0x12,..."
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${sha256}")
    set(${out} "${bytes}" PARENT_SCOPE)
endfunction()

macro(conqueror_media_package name version)
    cmake_parse_arguments(MP "" "URL;SIZE;SHA256" "FILES" ${ARGN})
    set(MEDIA_FILES_${name} "${MP_FILES}")
    math(EXPR MEDIA_MB_${name} "(${MP_SIZE} + 524288) / 1048576")      # for the texts of setup
    set(mp_rows "")
    set(mp_left ${MP_FILES})
    set(mp_n 0)
    while(mp_left)
        list(POP_FRONT mp_left mp_file mp_sum)
        media_bytes("${mp_sum}" mp_bytes)
        string(APPEND mp_rows "    { \"${mp_file}\", { ${mp_bytes} } },\n")
        math(EXPR mp_n "${mp_n} + 1")
    endwhile()
    media_bytes("${MP_SHA256}" mp_bytes)
    string(APPEND media_files "static const MediaFile files_${name}[] = {\n${mp_rows}};\n")
    string(APPEND media_entries "    { \"${name}\", \"${version}\", \"${MP_URL}\", ${MP_SIZE}u, { ${mp_bytes} }, files_${name}, ${mp_n} },\n")
    math(EXPR media_count "${media_count} + 1")
endmacro()

# Tells when the files of this build are not the files of the package: the portable ZIP then has other tools than an installed copy.
function(conqueror_media_same name)
    set(left ${MEDIA_FILES_${name}})
    while(left)
        list(POP_FRONT left file sum)
        foreach(path ${ARGN})
            get_filename_component(own "${path}" NAME)
            if(own STREQUAL file)
                file(SHA256 "${path}" got)
                if(NOT got STREQUAL sum)
                    message(WARNING "${path} is not the file of the package ${name} in cmake/media_packages.cmake")
                endif()
            endif()
        endforeach()
    endwhile()
endfunction()

conqueror_media_package(ffmpeg n8.1.3-1018
    URL https://github.com/CoolNinja2009/Conqueror/releases/download/media-ffmpeg-n8.1.3-1018/ffmpeg-n8.1.3-1018.7z
    SIZE 40710309
    SHA256 229b24fb84e43908b99982924643b660e44d2e9d399cb8718e1ca51923011d19
    FILES
        avcodec-62.dll 20c9273f71fd94bb9b55b6f57493101c1bf211a02a4b987e77e4707d9eef0da0
        avdevice-62.dll 8cf5d055fd305a9a201246463c7659a3619813b0faa2619d5e536a4cef1e3051
        avfilter-11.dll a9af0928a3b91d8d53f1ec230e3772bc2ba76a742da70af6d5ea2df974c99339
        avformat-62.dll b8cd8fb5ed6cd12825b1c4bd2b5f62f04120a8214ee6a969b861f0f40cd56c04
        avutil-60.dll 0b1870622b21d574c1a3a47e4d3f8cd60a01f699c2eefb8ed6a1798e641e107d
        ffmpeg.exe fba2d2584579a961c879d58491d572fc805ceb60c67c959c4c0d8405d1a65cb9
        ffprobe.exe 1fe13b4565ae136e4f37bc9d6e1f9bf1ffd8986655e95e6b7ae50283f36d9342
        swresample-6.dll a2678653b0111da64b1514a995265ce0f7b055c7b71aade6d293d1c8fd38fa16
        swscale-9.dll 97587940fa9003e2b245b8b5fea040c57c0dd1561cfa05b0cd0e93b29a4aad28)
conqueror_media_package(mpv 20261208
    URL https://github.com/CoolNinja2009/Conqueror/releases/download/media-mpv-20261208/mpv-20261208.7z
    SIZE 32100728
    SHA256 110ec599ede69c3fef4065ff109414c9db6c939e2595ea8b799396f55bcb8fa1
    FILES
        libmpv-2.dll 514c4f764d24c5c9633b8a90300c29da00e14aa4ecf19cce54decb2c7ff5326e)
if(NOT media_count EQUAL 2)
    message(FATAL_ERROR "cmake/media_packages.cmake: MEDIA_PACKAGES in src/mediapack.h is 2, and the list has ${media_count}")
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/mediapack_table.c" @ONLY CONTENT
"/* Made from cmake/media_packages.cmake. Do not change it. */
#include \"mediapack.h\"

@media_files@
const MediaPackage media_packages[MEDIA_PACKAGES] = {
@media_entries@};
")
