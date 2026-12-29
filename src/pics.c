/* pics.c: the table of the files that have a picture (pics.h). A new format needs one word here, and a reader in doc_pic.c unless ffmpeg
 * can read it. */
#include "pics.h"
#include "plat/plat.h"

#include <string.h>

/* Words with one space around each. */
static const char plain[] = " jpg jpeg jpe jfif png apng gif webp bmp dib heic heif hif avif tif tiff ico jxr wdp ";
static const char raw[] = " cr2 cr3 crw nef nrw arw srf sr2 dng orf ori rw2 raf pef srw 3fr fff erf kdc dc2 k25 mrw raw rwl x3f iiq cap mos "
                          "mef dcr gpr bay cs1 qtk ";
/* ffmpeg reads these. */
static const char ffmpeg[] = " jxl jp2 j2k j2c jpc jpf jpx exr dds qoi pcx pcd pct pict pic sgi rgb rgba bw ras sun xbm xpm xwd dpx cin fits "
                             "fit fts wbmp pam pbm pgm ppm pnm pfm phm iff ilbm lbm jls tga icb vda vst txd svg svgz ";
/* doc_pic.c reads these. */
static const char own[] = " psd psb xcf ase aseprite kra krz ora sketch fig xd procreate afphoto afdesign afpub af ai ait eps epsf indd indt "
                          "cdr cdt skp dwg rvt rfa rte sldprt sldasm slddrw blend blend1 fcstd f3d "
                          "stl obj ply off glb gltf 3mf gcode gco hdr icns cur "
                          "epub mobi azw azw3 prc fb2 fbz cbz cbt pages numbers key mscz apk ipa ttf otf ttc otc woff ";
static const char doc[] = " pdf pptx pptm ppsx ppsm potx odp otp odt ott ods ots odg otg docx docm xlsx xlsm vsdx ";
static const char text[] = " svg obj ply off stl gltf gcode gco eps epsf ai fb2 xbm xpm pbm pgm ppm pnm key raw pic rgb cap prc ase fit ";
static const char book[] = " epub cbz cbt fbz ";

static bool in(const char *list, const char *ext) {
    size_t n = ext ? strlen(ext) : 0;
    char word[16];
    if (!n || n > sizeof word - 3) return false;
    word[0] = ' ';
    for (size_t i = 0; i < n; i++) {
        if (ext[i] == ' ') return false;
        word[i + 1] = ext[i] >= 'A' && ext[i] <= 'Z' ? (char)(ext[i] + 32) : ext[i];
    }
    word[n + 1] = ' ';
    word[n + 2] = 0;
    return strstr(list, word) != NULL;
}

PicClass pics_class(const char *ext) {
    if (in(plain, ext)) return PIC_PLAIN;
    if (in(raw, ext)) return PIC_RAW;
    if (in(ffmpeg, ext) || in(own, ext)) return PIC_MADE;
    return in(doc, ext) ? PIC_DOC : PIC_NONE;
}

void pics_ext(const wchar_t *path, char *out, int cap) {
    const wchar_t *dot = NULL, *leaf = path ? path : L"";
    for (const wchar_t *p = leaf; *p; p++) {
        if (plat_is_sep(*p)) dot = NULL, leaf = p + 1;
        else if (*p == L'.' && p > leaf) dot = p + 1;    /* ".jpg" is a name without an extension */
    }
    int n = 0;
    out[0] = 0;
    if (!dot) return;
    for (; dot[n]; n++) {
        if (n >= cap - 1 || dot[n] > 126) { out[0] = 0; return; }
        out[n] = dot[n] >= L'A' && dot[n] <= L'Z' ? (char)(dot[n] + 32) : (char)dot[n];
    }
    out[n] = 0;
}

PicClass pics_class_of(const wchar_t *path) {
    char ext[16];
    pics_ext(path, ext, sizeof ext);
    return pics_class(ext);
}

bool pics_by_ffmpeg(const char *ext) { return in(ffmpeg, ext); }
bool pics_can_be_text(const char *ext) { return in(text, ext); }
bool pics_is_book(const char *ext) { return in(book, ext); }
bool pics_wants_paper(const char *ext) { return in(" svg svgz ", ext); }

bool pics_header_size(const uint8_t *b, int n, int *w, int *h) {
#define BE4(p) ((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (p)[3])
#define LE4(p) ((uint32_t)(p)[3] << 24 | (uint32_t)(p)[2] << 16 | (uint32_t)(p)[1] << 8 | (p)[0])
    uint32_t x = 0, y = 0;
    if (n >= 26 && !memcmp(b, "8BPS", 4)) y = BE4(b + 14), x = BE4(b + 18);
    else if (n >= 12 && !memcmp(b, "qoif", 4)) x = BE4(b + 4), y = BE4(b + 8);
    else if (n >= 20 && !memcmp(b, "DDS ", 4)) y = LE4(b + 12), x = LE4(b + 16);
    else if (n >= 22 && !memcmp(b, "gimp xcf ", 9)) x = BE4(b + 14), y = BE4(b + 18);
#undef BE4
#undef LE4
    if (!x || !y || x > 1000000 || y > 1000000) return false;
    *w = (int)x;
    *h = (int)y;
    return true;
}
