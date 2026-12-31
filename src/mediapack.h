/* mediapack.h: the packages of ffmpeg and libmpv for this version (docs/plans/m33-small-setup.md). cmake/media_packages.cmake is the only
 * list, and the build makes mediapack_table.c from it. */
#ifndef CONQUEROR_MEDIAPACK_H
#define CONQUEROR_MEDIAPACK_H

#include <stdint.h>

typedef struct MediaFile { const char *name; uint8_t sum[32]; } MediaFile;      /* a program or a DLL, and its SHA-256 */
typedef struct MediaPackage {
    const char *name, *version, *url;   /* "ffmpeg", its version, the address of the .7z */
    uint64_t size;                      /* bytes of the .7z */
    uint8_t sum[32];                    /* SHA-256 of the .7z */
    const MediaFile *files;             /* without the license files */
    int count;
} MediaPackage;

#define MEDIA_PACKAGES 2
extern const MediaPackage media_packages[MEDIA_PACKAGES];

#endif
