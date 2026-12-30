/* acoustid.h: the requests and the answers of AcoustID (https://acoustid.org/webservice), which knows a recording from a fingerprint of its
 * sound. Pure: src/play/soundid.c makes the fingerprint and asks. A build without an application key gives "" from acoustid_app_key:
 * then the player shows and sends nothing of this. */
#ifndef CONQUEROR_ACOUSTID_H
#define CONQUEROR_ACOUSTID_H

#include <stdbool.h>
#include <stddef.h>

#include "tagfind.h"

#define ACOUSTID_KEY 64

typedef enum AidAnswer {
    AID_OK,          /* a valid answer. The match can be TAG_NONE */
    AID_NOTHING,     /* no valid answer, or an error of the server: ask again later */
    AID_BUSY,        /* too many requests */
    AID_NEEDS_USER,  /* no user key */
    AID_BAD_KEY,     /* the application key or the user key is wrong: link_status tells which one */
} AidAnswer;

typedef struct AidFound { TagMatch match; char title[256], artist[256]; } AidFound;

/* The key of this program: from the build (CMake, CONQUEROR_ACOUSTID_KEY), else from the variable with this name, else "". */
const char *acoustid_app_key(void);
/* A key has letters, digits, - and _ only, so it is safe in a header. */
bool acoustid_key_ok(const char *key);
/* The form for a lookup. False: the length or the fingerprint is not usable. */
bool acoustid_body(double length, const char *print, char *out, size_t cap);
/* title: a usable title that the file has, or "". */
AidAnswer acoustid_read(const char *json, size_t len, double length, const char *title, AidFound *out);

/* The connection of a user: the new key, the short code and the page for it. */
typedef struct AidLink { char key[ACOUSTID_KEY], code[24], url[200]; } AidLink;
AidAnswer acoustid_link_read(const char *json, size_t len, AidLink *out);
typedef enum AidState { AID_PENDING, AID_APPROVED, AID_DECLINED, AID_EXPIRED, AID_UNKNOWN } AidState;   /* DECLINED: also revoked */
AidAnswer acoustid_status_read(const char *json, size_t len, AidState *out);

#endif
