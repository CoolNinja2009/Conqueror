# Notices of the bundled ffmpeg

Conqueror ships `ffmpeg.exe`, `ffprobe.exe` and their DLLs from the BtbN FFmpeg-Builds release
`ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-shared-8.1` (tag `autobuild-2026-11-30-12-45`). The files are unchanged.
The libraries of FFmpeg are DLLs. The build links the other libraries below statically into these DLLs. Each library keeps its own
license.

The files of this folder:

- `LICENSE.txt`: the license of the programs as a whole (the LGPL version 3, from the release zip).
- `COPYING.GPLv3`: the text of the GPL version 3. The LGPL version 3 refers to it.
- `SOURCE.txt`: where the source code of FFmpeg and of the libraries is.
- `NOTICES.md`: this file.
- `notices/`: one file for each library. Each file has the copyright lines and the full license text from the source
  of the library at the pinned commit. Patent license files are included where a library has one.

The configuration line of `ffmpeg.exe -version` has `--enable-version3`, and it has no `--enable-gpl` and no
`--enable-nonfree`.

## How this list was made

1. Read the build scripts (`scripts.d/`) of https://github.com/BtbN/FFmpeg-Builds at the tag
   `autobuild-2026-11-30-12-45`. Each script pins one library to a repository and a commit, a tag or a revision.
2. Follow the dependencies of the variant `win64-lgpl` for FFmpeg 8.1 (`variants/win64-lgpl.sh`, `addins/8.1.sh`)
   from `scripts.d/zz-final.sh`. Keep only the scripts that are enabled for this variant and this target.
3. Compare the result with the configuration line of `ffmpeg.exe -version`.
4. Copy the license files from the repository of each library at the pinned commit. For the submodules, use the
   commit that the library pins.

## Libraries

The column "FFmpeg option" gives the option of the configuration line. A library with no option is a dependency of
the library that the column names.

| Library | FFmpeg option | Version or commit | License (SPDX) | Notice file | Source |
|---|---|---|---|---|---|
| GCC runtime libraries (libgcc, libstdc++, libgomp) of GCC 16.2.0 | --extra-libs=-lgomp | tag `releases/gcc-16.2.0` (commit `1831ac03fd08e3400c16b29f21762e6b326a618d`) | GPL-3.0-or-later WITH GCC-exception-3.1 | [`notices/gcc-runtime.txt`](notices/gcc-runtime.txt) | https://gcc.gnu.org/git/gcc.git |
| mingw-w64 (CRT, headers and winpthreads) | --disable-w32threads --enable-pthreads | commit `41eb042358a52011b35350392130dcdc94a8ead8` | ZPL-2.1, MIT and public domain parts (see the files; SPDX expression not confirmed) | [`notices/mingw-w64.txt`](notices/mingw-w64.txt) | https://git.code.sf.net/p/mingw-w64/mingw-w64 |
| mingw-std-threads | (used by libopenmpt: MPT_WITH_MINGWSTDTHREADS) | commit `c931bac289dd431f1dd30fc4a5d1a7be36668073` | BSD-2-Clause | [`notices/mingw-std-threads.txt`](notices/mingw-std-threads.txt) | https://github.com/meganz/mingw-std-threads |
| Rust standard library | (used by librav1e and librsvg) | commit `0ef1bc386059596dada8fb65b50425aab2ea637a` | MIT OR Apache-2.0 | [`notices/rust-std.txt`](notices/rust-std.txt) | https://github.com/rust-lang/rust |
| zlib | --enable-zlib | commit `99623ef7097352da7993ba614161fd6a311e046e` | Zlib | [`notices/zlib.txt`](notices/zlib.txt) | https://github.com/madler/zlib |
| GNU libiconv | --enable-iconv | commit `baaba39736e3b498e1597bf0e5e899b1f753fb01` | LGPL-2.1-or-later | [`notices/libiconv.txt`](notices/libiconv.txt) | https://git.savannah.gnu.org/git/libiconv.git |
| libxml2 | --enable-libxml2 | commit `21c8223ac091b81d5914c52eb20b1b063e29cb92` | MIT | [`notices/libxml2.txt`](notices/libxml2.txt) | https://github.com/GNOME/libxml2 |
| GNU FriBidi | --enable-libfribidi | commit `15393e4937aa95bcf865d92143735746aeb654fa` | LGPL-2.1-or-later | [`notices/fribidi.txt`](notices/fribidi.txt) | https://github.com/fribidi/fribidi |
| GNU MP (GMP) | --enable-gmp | commit `f9095918ead819c0a2340232891b5acac24b8085` | LGPL-3.0-or-later OR GPL-2.0-or-later | [`notices/gmp.txt`](notices/gmp.txt) | https://github.com/BtbN/gmplib |
| libogg | (used by libvorbis, libtheora and libopenmpt) | commit `06a5e0262cdc28aa4ae6797627a783b5010440f0` | BSD-3-Clause | [`notices/libogg.txt`](notices/libogg.txt) | https://github.com/xiph/ogg |
| libpng | (used by cairo and libaribb24) | commit `5408ee7a2e56555cc4b0acc4051ae241fee38cf3` | libpng-2.0 | [`notices/libpng.txt`](notices/libpng.txt) | https://github.com/glennrp/libpng |
| liblzma (XZ Utils) | --enable-lzma | commit `f54febc540607b3bdee0a0e6793355df2a7e9f61` | 0BSD | [`notices/lzma.txt`](notices/lzma.txt) | https://github.com/tukaani-project/xz |
| OpenSSL | (used by libssh and libsrt; FFmpeg uses schannel for TLS) | tag `openssl-3.6.5` (commit `f93be98fe7c796e92fc999dd1a21a5212d4e4f8e`) | Apache-2.0 | [`notices/openssl.txt`](notices/openssl.txt) | https://github.com/openssl/openssl |
| Brotli | (used by libjxl) | commit `3dce8720b74194027c7b4cf42dee5bd159786df5` | MIT | [`notices/brotli.txt`](notices/brotli.txt) | https://github.com/google/brotli |
| FreeType | --enable-libfreetype | commit `dbb00e529e69a2be629a9ef98498e4f9b188aab1` | FTL OR GPL-2.0-or-later (FTL is used here) | [`notices/libfreetype.txt`](notices/libfreetype.txt) | https://gitlab.freedesktop.org/freetype/freetype |
| Fontconfig | --enable-fontconfig | commit `bb21be622280981392c0335fc22202fbba46d247` | MIT-style permissive licenses (see COPYING; SPDX expression not confirmed) | [`notices/fontconfig.txt`](notices/fontconfig.txt) | https://gitlab.freedesktop.org/fontconfig/fontconfig |
| HarfBuzz | --enable-libharfbuzz | commit `8f1a4e0634a35182e5dd04401edcf57acf5eb12e` | MIT-Modern-Variant AND MIT (see the COPYING files) | [`notices/libharfbuzz.txt`](notices/libharfbuzz.txt) | https://github.com/harfbuzz/harfbuzz |
| Little CMS (lcms2) | --enable-lcms2 | commit `ed288c301bd85eaabcb9e1ae0f73540c5f129e1e` | MIT | [`notices/lcms2.txt`](notices/lcms2.txt) | https://github.com/mm2/Little-CMS |
| libffi | (used by GLib) | commit `de7afe7aa9e8ab7ac36429428a7222caae1e7988` | MIT | [`notices/libffi.txt`](notices/libffi.txt) | https://github.com/libffi/libffi |
| libsamplerate | (used by SDL2) | commit `0844c208f683527c08ea8a80acc13b398aa9c8bf` | BSD-2-Clause | [`notices/libsamplerate.txt`](notices/libsamplerate.txt) | https://github.com/libsndfile/libsamplerate |
| libudfread | (used by libbluray) | commit `b0bc6957e7e07d5f35391f210596d9eb71cffdd9` | LGPL-2.1-or-later | [`notices/libudfread.txt`](notices/libudfread.txt) | https://code.videolan.org/videolan/libudfread |
| libunibreak | (used by libass) | commit `ff24f284a567a006c183b3507b6c650d6ec68b94` | Zlib | [`notices/libunibreak.txt`](notices/libunibreak.txt) | https://github.com/adah1972/libunibreak |
| libvorbis | --enable-libvorbis | commit `1b75110b5a2754ba1931d82dd83cb822b266a21d` | BSD-3-Clause | [`notices/libvorbis.txt`](notices/libvorbis.txt) | https://github.com/xiph/vorbis |
| OpenCL-Headers | --enable-opencl | commit `82f60316cc142e7b21dc1d8983b26de18858fbd9` | Apache-2.0 | [`notices/opencl-headers.txt`](notices/opencl-headers.txt) | https://github.com/KhronosGroup/OpenCL-Headers |
| OpenCL-ICD-Loader | --enable-opencl | commit `d0be526adb156de7f701024acc811182c984d4c5` | Apache-2.0 | [`notices/opencl-icd-loader.txt`](notices/opencl-icd-loader.txt) | https://github.com/KhronosGroup/OpenCL-ICD-Loader |
| PCRE2 | (used by GLib) | commit `49d26bca00694ae940adde6d8bd056d8bfc168fa` | BSD-3-Clause WITH PCRE2-exception | [`notices/pcre2.txt`](notices/pcre2.txt) | https://github.com/PCRE2Project/pcre2 |
| pixman | (used by cairo) | commit `b88b92e512a33a222e08352e87ff90a57d33c7b5` | MIT | [`notices/pixman.txt`](notices/pixman.txt) | https://gitlab.freedesktop.org/pixman/pixman |
| libvmaf (VMAF) | --enable-libvmaf | commit `cf677baaa039723876fff8c2677164f25102e684` | BSD-2-Clause-Patent | [`notices/libvmaf.txt`](notices/libvmaf.txt) | https://github.com/Netflix/vmaf |
| xxHash | (used by libplacebo) | commit `2ec67caeb18ec15ae60c0853174331089acddfc0` | BSD-2-Clause | [`notices/xxhash.txt`](notices/xxhash.txt) | https://github.com/Cyan4973/xxHash |
| Vulkan-Headers | --enable-vulkan | tag `v1.4.368` (commit `753d0fa284e803beabb4d5d1ab91a4f2d8a4a6a9`) | Apache-2.0 OR MIT | [`notices/vulkan-headers.txt`](notices/vulkan-headers.txt) | https://github.com/KhronosGroup/Vulkan-Headers |
| Vulkan-Shim-Loader | --enable-vulkan | commit `65b3936528cd92eb4ea3de485d03f858a3850484` | MIT | [`notices/vulkan-shim-loader.txt`](notices/vulkan-shim-loader.txt) | https://github.com/BtbN/Vulkan-Shim-Loader |
| shaderc | --enable-libshaderc | commit `05814952134d09f8b54ae925afe578fc341cf6c1` | Apache-2.0 | [`notices/libshaderc.txt`](notices/libshaderc.txt) | https://github.com/google/shaderc |
| glslang (in shaderc) | (part of shaderc) | commit `385445a87d21d7a5c7bee2f7bef8a87850f6bf28` | BSD-3-Clause, BSD-2-Clause, MIT and Apache-2.0 parts (see LICENSE.txt; SPDX expression not confirmed) | [`notices/glslang.txt`](notices/glslang.txt) | https://github.com/KhronosGroup/glslang |
| SPIRV-Tools (in shaderc) | (part of shaderc) | commit `45d4e0402a9900af83e97fe8ed6786f4c33bf65c` | Apache-2.0 | [`notices/spirv-tools.txt`](notices/spirv-tools.txt) | https://github.com/KhronosGroup/SPIRV-Tools |
| SPIRV-Cross | (used by libplacebo) | commit `57e4efcc84112abcd426dc5ec248b5339bee04f2` | Apache-2.0 | [`notices/spirv-cross.txt`](notices/spirv-cross.txt) | https://github.com/KhronosGroup/SPIRV-Cross |
| SPIRV-Headers | (used by shaderc) | commit `5c6004e758e0c80185ef2cee93ae5c10fa342a5b` | MIT-style licenses (see LICENSE; SPDX expression not confirmed) | [`notices/spirv-headers.txt`](notices/spirv-headers.txt) | https://github.com/KhronosGroup/SPIRV-Headers |
| AMD AMF (headers) | --enable-amf | commit `57ee0cfb0e1a08d9041f77435653794c1b012be0` | MIT | [`notices/amf.txt`](notices/amf.txt) | https://github.com/GPUOpen-LibrariesAndSDKs/AMF |
| libaom (AV1 codec) | --enable-libaom | commit `aac27b8f291ed449fac576bcce0ad0ca189be851` | BSD-2-Clause | [`notices/libaom.txt`](notices/libaom.txt) | https://aomedia.googlesource.com/aom |
| Chromaprint | --enable-chromaprint | commit `3b38c100022bdfb49be7797c4828a476f1621d55` | MIT AND LGPL-2.1-or-later AND BSD-3-Clause (see LICENSE.md) | [`notices/chromaprint.txt`](notices/chromaprint.txt) | https://github.com/acoustid/chromaprint |
| dav1d | --enable-libdav1d | commit `6c7bee685677fd997a431302be4fea8ea4017606` | BSD-2-Clause | [`notices/libdav1d.txt`](notices/libdav1d.txt) | https://code.videolan.org/videolan/dav1d |
| nv-codec-headers (ffnvcodec) | --enable-ffnvcodec --enable-cuda-llvm | commit `f2053071ea93137255b6dcf42e9b4c9e0965a44e` | MIT | [`notices/ffnvcodec.txt`](notices/ffnvcodec.txt) | https://github.com/FFmpeg/nv-codec-headers |
| Game_Music_Emu (libgme) | --enable-libgme | commit `8238afd9503a59ffcec0e2685584d5ce819ad7c6` | LGPL-2.1-or-later | [`notices/libgme.txt`](notices/libgme.txt) | https://github.com/libgme/game-music-emu |
| Kvazaar | --enable-libkvazaar | commit `ec7562da7f5971f9fa3f984db358371e74bf3c7d` | BSD-3-Clause | [`notices/libkvazaar.txt`](notices/libkvazaar.txt) | https://github.com/ultravideo/kvazaar |
| LCEVCdec (V-Nova) | --enable-liblcevc-dec | commit `e295d8438ba554bc541fb269baa9cbd567b626a8` | BSD-3-Clause-Clear | [`notices/liblcevc-dec.txt`](notices/liblcevc-dec.txt) | https://github.com/v-novaltd/LCEVCdec |
| aribb24 | --enable-libaribb24 | commit `5e9be272f96e00f15a2f3c5f8ba7e124862aec38` | LGPL-2.1-or-later (COPYING has the LGPL 3 text) | [`notices/libaribb24.txt`](notices/libaribb24.txt) | https://github.com/nkoriyama/aribb24 |
| libaribcaption | --enable-libaribcaption | commit `d59c9d6403645dd7e8098b02b887a6723b15259b` | MIT | [`notices/libaribcaption.txt`](notices/libaribcaption.txt) | https://github.com/xqq/libaribcaption |
| libass | --enable-libass | commit `21b5a54fceff49c126c201d4b51c6445287a5072` | ISC | [`notices/libass.txt`](notices/libass.txt) | https://github.com/libass/libass |
| libbluray | --enable-libbluray | commit `4613535451af402c6d72665e8cd88be1b29c9158` | LGPL-2.1-or-later | [`notices/libbluray.txt`](notices/libbluray.txt) | https://code.videolan.org/videolan/libbluray |
| libjxl (JPEG XL) | --enable-libjxl | commit `a14f4e0ff32c07cbd19eae144c850e8bbfee2261` | BSD-3-Clause | [`notices/libjxl.txt`](notices/libjxl.txt) | https://github.com/libjxl/libjxl |
| Highway (in libjxl) | (part of libjxl) | commit `457c891775a7397bdb0376bb1031e6e027af1c48` | Apache-2.0 OR BSD-3-Clause | [`notices/highway.txt`](notices/highway.txt) | https://github.com/google/highway |
| LAME (libmp3lame) | --enable-libmp3lame | SVN revision 7153 | LGPL-2.0-or-later | [`notices/libmp3lame.txt`](notices/libmp3lame.txt) | https://svn.code.sf.net/p/lame/svn/trunk/lame |
| Opus | --enable-libopus | commit `f1afc4222aff7c5456d27581ec618ae64158fbe1` | BSD-3-Clause | [`notices/libopus.txt`](notices/libopus.txt) | https://github.com/xiph/opus |
| libplacebo | --enable-libplacebo | commit `e608e5b799b6515af2689fddbbed66ffae7b724c` | LGPL-2.1-or-later | [`notices/libplacebo.txt`](notices/libplacebo.txt) | https://code.videolan.org/videolan/libplacebo |
| fast_float (in libplacebo) | (part of libplacebo) | commit `97b54ca9e75f5303507699d27c6b4f4efe4641a1` | Apache-2.0 OR BSL-1.0 OR MIT | [`notices/fast_float.txt`](notices/fast_float.txt) | https://github.com/fastfloat/fast_float |
| librist | --enable-librist | commit `a911bee8904d88beb1ccd3349ff9a3de1cadc1a6` | BSD-2-Clause | [`notices/librist.txt`](notices/librist.txt) | https://code.videolan.org/rist/librist |
| Mbed TLS | (used by librist) | tag `v4.3.0` (commit `7ad5d99db40801b48b4e2b713d567d40d34ff7c8`) | Apache-2.0 OR GPL-2.0-or-later | [`notices/mbedtls.txt`](notices/mbedtls.txt) | https://github.com/Mbed-TLS/mbedtls |
| TF-PSA-Crypto (in mbedtls) | (part of Mbed TLS) | commit `1161f3fc92b07e4d9f88a80ea735891de20308a7` | Apache-2.0 OR GPL-2.0-or-later | [`notices/tf-psa-crypto.txt`](notices/tf-psa-crypto.txt) | https://github.com/Mbed-TLS/TF-PSA-Crypto |
| librsvg | --enable-librsvg | commit `a6ab2529560de5e17551a9ca3ed9e8a9b9bc9a2e` | LGPL-2.1-or-later | [`notices/librsvg.txt`](notices/librsvg.txt) | https://github.com/GNOME/librsvg |
| GLib | (used by librsvg) | commit `5cf924587ed152260d85c6ca8733546bcad5ee42` | LGPL-2.1-or-later | [`notices/glib.txt`](notices/glib.txt) | https://github.com/GNOME/glib |
| gvdb (in glib) | (part of GLib) | commit `93b9891602b0428e1303ba6e94b46de6a11314f8` | LGPL-2.1-or-later | [`notices/gvdb.txt`](notices/gvdb.txt) | https://gitlab.gnome.org/GNOME/gvdb |
| proxy-libintl (in glib) | (part of GLib) | tag `0.5` (commit `33934de09af6a6627eb44e310a8079df009abdbb`) | LGPL-2.0-or-later | [`notices/proxy-libintl.txt`](notices/proxy-libintl.txt) | https://github.com/frida/proxy-libintl |
| cairo | (used by librsvg) | commit `07adef44b00a9765e9bdb92c4e6f3772debc83c2` | LGPL-2.1-only OR MPL-1.1 | [`notices/cairo.txt`](notices/cairo.txt) | https://gitlab.freedesktop.org/cairo/cairo |
| Pango | (used by librsvg) | commit `6bd640fdbdfe4d751cc17e0fff25caa6a372d303` | LGPL-2.0-or-later | [`notices/pango.txt`](notices/pango.txt) | https://github.com/GNOME/pango |
| libssh | --enable-libssh | commit `5138d46fd3b844d525b05938bf55a6d0d924c8d2` | LGPL-2.1-or-later | [`notices/libssh.txt`](notices/libssh.txt) | https://gitlab.com/libssh/libssh-mirror |
| libtheora | --enable-libtheora | commit `28fd5ec77f0ad0e07a371cef1047828116f6bd8a` | BSD-3-Clause | [`notices/libtheora.txt`](notices/libtheora.txt) | https://github.com/xiph/theora |
| libvpx (VP8 and VP9) | --enable-libvpx | commit `7e000a41a7727d5b9477dbbe5727431560d6a16c` | BSD-3-Clause | [`notices/libvpx.txt`](notices/libvpx.txt) | https://chromium.googlesource.com/webm/libvpx |
| libwebp | --enable-libwebp | commit `67b8354c37d21f36d6d5cdd027ca0bcf94d3243d` | BSD-3-Clause | [`notices/libwebp.txt`](notices/libwebp.txt) | https://chromium.googlesource.com/webm/libwebp |
| ZeroMQ (libzmq) | --enable-libzmq | commit `46493370217ac135246617fa2f6ac819d8b61bfc` | MPL-2.0 | [`notices/libzmq.txt`](notices/libzmq.txt) | https://github.com/zeromq/libzmq |
| LV2 | --enable-lv2 | commit `3c57dae600a5ad8d05acd53ee3490f7d91cb7be6` | ISC | [`notices/lv2.txt`](notices/lv2.txt) | https://github.com/lv2/lv2 |
| Serd | --enable-lv2 | commit `b621b0bc790d1e8102d3138ead16b974ddda8432` | ISC | [`notices/serd.txt`](notices/serd.txt) | https://github.com/drobilla/serd |
| Zix | --enable-lv2 | commit `17d632393f5addb6fa24dda2927b96515407cca7` | ISC | [`notices/zix.txt`](notices/zix.txt) | https://github.com/drobilla/zix |
| Sord | --enable-lv2 | commit `4b5232bb91e7f2f1b84df384494d073fabbcd312` | ISC | [`notices/sord.txt`](notices/sord.txt) | https://github.com/drobilla/sord |
| Sratom | --enable-lv2 | commit `9e8ee84eed502e6030ce8bb49694fd28542b08fc` | ISC | [`notices/sratom.txt`](notices/sratom.txt) | https://github.com/lv2/sratom |
| Lilv | --enable-lv2 | commit `4b8f30055fa5cb4134a2eb45fc1555bc04289314` | ISC | [`notices/lilv.txt`](notices/lilv.txt) | https://github.com/lv2/lilv |
| Intel VPL (libvpl dispatcher) | --enable-libvpl | commit `412c5cffe3022d5ebb8a955c3b30afe7bd2e3929` | MIT | [`notices/libvpl.txt`](notices/libvpl.txt) | https://github.com/intel/libvpl |
| OpenAL Soft | --enable-openal | commit `0609c8df5848040a13d67d790ac65ed95fad265f` | LGPL-2.0-or-later, with BSD-3-Clause, Apache-2.0 and pffft parts (see the files) | [`notices/openal.txt`](notices/openal.txt) | https://github.com/kcat/openal-soft |
| OpenAPV | --enable-liboapv | commit `3f0291391dbb1fbc27229b2543aad4ce778b0d72` | BSD-3-Clause | [`notices/liboapv.txt`](notices/liboapv.txt) | https://github.com/AcademySoftwareFoundation/openapv |
| OpenCORE AMR (opencore-amr) | --enable-libopencore-amrnb --enable-libopencore-amrwb | commit `7dba8c32238418ce0b316a852b2224df586ca896` | Apache-2.0 | [`notices/libopencore-amr.txt`](notices/libopencore-amr.txt) | https://git.code.sf.net/p/opencore-amr/code |
| OpenH264 | --enable-libopenh264 | commit `1bca62311e447fd9c39fc93de2c4b96cd5ce971c` | BSD-2-Clause | [`notices/libopenh264.txt`](notices/libopenh264.txt) | https://github.com/cisco/openh264 |
| OpenJPEG | --enable-libopenjpeg | commit `8314119b067c0fc77834731168daaebd379fdb12` | BSD-2-Clause | [`notices/libopenjpeg.txt`](notices/libopenjpeg.txt) | https://github.com/uclouvain/openjpeg |
| libopenmpt | --enable-libopenmpt | commit `ad7ba02b3fd1212e65cca02c41476af4368491ce` | BSD-3-Clause | [`notices/libopenmpt.txt`](notices/libopenmpt.txt) | https://github.com/OpenMPT/openmpt |
| rav1e | --enable-librav1e | commit `31435de9d76fddd38f6dcc31d4014574cebb2092` | BSD-2-Clause | [`notices/librav1e.txt`](notices/librav1e.txt) | https://github.com/xiph/rav1e |
| SDL 2 | --enable-sdl2 | commit `fe30456e94e89ef2cab50172121bffb7f7f50830` | Zlib | [`notices/sdl2.txt`](notices/sdl2.txt) | https://github.com/libsdl-org/SDL |
| Snappy | --enable-libsnappy | commit `946606459314e55d029c85f9a8c46f8809467f0f` | BSD-3-Clause | [`notices/libsnappy.txt`](notices/libsnappy.txt) | https://github.com/google/snappy |
| SoX Resampler (libsoxr) | --enable-libsoxr | commit `945b592b70470e29f917f4de89b4281fbbd540c0` | LGPL-2.1-or-later | [`notices/libsoxr.txt`](notices/libsoxr.txt) | https://git.code.sf.net/p/soxr/code |
| SRT | --enable-libsrt | commit `23af65f7dafb0f65b80312b859f80aeece557924` | MPL-2.0 | [`notices/libsrt.txt`](notices/libsrt.txt) | https://github.com/Haivision/srt |
| SVT-AV1 | --enable-libsvtav1 | commit `5fdf6b2f373bd96256bb6b45f892077b1b4431d9` | BSD-3-Clause-Clear | [`notices/libsvtav1.txt`](notices/libsvtav1.txt) | https://github.com/AOMediaCodec/SVT-AV1 |
| TwoLAME | --enable-libtwolame | commit `6fced852d4d5cfad58cf9dbe3ea619b08e87d398` | LGPL-2.1-or-later | [`notices/libtwolame.txt`](notices/libtwolame.txt) | https://github.com/njh/twolame |
| uavs3d | --enable-libuavs3d | commit `0e20d2c291853f196c68922a264bcd8471d75b68` | BSD-3-Clause | [`notices/libuavs3d.txt`](notices/libuavs3d.txt) | https://github.com/uavs3/uavs3d |
| libva (VA-API) | --enable-vaapi | commit `f052e984e0c8bf10784198cc311b23c567b1367f` | MIT | [`notices/libva.txt`](notices/libva.txt) | https://github.com/intel/libva |
| VapourSynth (headers) | --enable-vapoursynth | tag `R82` (commit `e0fadcc1c8977e99b11ce2e478996a867a939874`) | LGPL-2.1-or-later | [`notices/vapoursynth.txt`](notices/vapoursynth.txt) | https://github.com/vapoursynth/vapoursynth |
| VVenC | --enable-libvvenc | commit `7804c92e133983e5d81c88d0ae642201d73ee457` | BSD-3-Clause-Clear | [`notices/libvvenc.txt`](notices/libvvenc.txt) | https://github.com/fraunhoferhhi/vvenc |
| zimg | --enable-libzimg | commit `67e0603271c080e22c8429856dd4a8a56587e61e` | WTFPL | [`notices/libzimg.txt`](notices/libzimg.txt) | https://github.com/sekrit-twc/zimg |
| graphengine (in libzimg) | (part of zimg) | commit `cb5b2ce13384ec2491f0c37256ea210034799f69` | WTFPL | [`notices/graphengine.txt`](notices/graphengine.txt) | https://github.com/sekrit-twc/graphengine |
| Rust crates of librsvg and rav1e | (used by librsvg and librav1e) | the Cargo.lock files at the commits of librsvg and rav1e | not confirmed | [`notices/rust-crates.txt`](notices/rust-crates.txt) | https://crates.io/ |

Other options of the configuration line:

- `--enable-schannel`: FFmpeg uses Secure Channel of Windows for TLS. It is part of Windows, so it has no notice.
- `--enable-cuda-llvm`: FFmpeg compiles its CUDA filters with clang. It links no library; the CUDA headers are
  in `notices/ffnvcodec.txt`.
- `--enable-pthreads` and `--extra-libs=-lgomp`: winpthreads (`notices/mingw-w64.txt`) and libgomp
  (`notices/gcc-runtime.txt`).

## Patent licenses

These notice files include a patent license:

- `libaom.txt`, `librav1e.txt` and `libsvtav1.txt`: the Alliance for Open Media Patent License 1.0.
- `libvmaf.txt`: the BSD+Patent license (BSD-2-Clause-Patent).
- `libvpx.txt` and `libwebp.txt`: the additional IP rights grant (patents) of the WebM project.
- `libjxl.txt`: the additional IP rights grant (patents) of the JPEG XL project.

The COPYING file of LCEVCdec (`liblcevc-dec.txt`) says that it grants no patent licenses.

## Not confirmed

- The license texts of the Rust crates in librsvg and rav1e are not confirmed and are not copied here.
  `notices/rust-crates.txt` lists the crates of the two Cargo.lock files.
- Where the column "License (SPDX)" says "SPDX expression not confirmed", the license text is copied, but the
  SPDX expression for the combination of the files is not confirmed. Read the notice file.
- The license files and the source headers that were read for libplacebo, librsvg, zimg and graphengine have no
  copyright line. Their license texts are confirmed.

## Not in this build

The build scripts at the tag also have these libraries. The scripts disable them for the variant `win64-lgpl` or
for FFmpeg 8.1, or no enabled library depends on them: x264, x265, xavs2, davs2, Xvid, fdk-aac, frei0r, AviSynth+,
Rubber Band, vid.stab, libdvdcss, libdvdread, libdvdnav, zvbi, whisper.cpp, libcurl (with libpsl, nghttp2,
nghttp3 and ngtcp2), PulseAudio, the X11 libraries, libdrm, libpciaccess, FFTW and zstd. The build scripts at the
tag have no script for bzip2 or expat.
