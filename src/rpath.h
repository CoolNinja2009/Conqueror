/* rpath.h: remote locations as paths. A tab shows a remote folder with a path such as
 * "sftp://me@host/home/me", "s3://minio:9000/bucket/photos" or "smb://server/share/docs". The root of the location
 * is the scheme, the server and (for s3 and smb) the bucket or the share, and a "/": "sftp://me@host/". The rest
 * is the folder in the location, with "/" between the parts. The util.h path functions (parent, leaf, join, root)
 * know this form, so Up, the breadcrumb bar and history work as they do for local folders. No I/O here. */
#ifndef CONQUEROR_RPATH_H
#define CONQUEROR_RPATH_H

#include <stdbool.h>
#include <wchar.h>

/* True when p starts with a scheme of a remote location: sftp, ftp, ftps, dav, davs, webdav, webdavs, s3,
 * s3+http, smb, drive, peer (the shares of a computer of the Conqueror network: "peer://<device>/") (case does not
 * matter). */
bool rpath_is_remote(const wchar_t *p);
/* A drive that Conqueror only reads ("drive://<key>/a", rodrives.h). It is remote too. */
bool rpath_is_drive(const wchar_t *p);
/* The length of the root, "/" included ("sftp://host/" is 12), or 0 when p is not remote. A root without its
 * "/" ("sftp://host") counts as the whole of p. */
int  rpath_root_len(const wchar_t *p);
/* The normal form: a lowercase scheme, "/" in place of "\", no empty, "." or trailing parts, "/" after the root.
 * False when p is not remote, has no server, names no bucket or share where it needs one, or has a ".." part. */
bool rpath_normalize(const wchar_t *p, wchar_t *out, int cap);
/* Splits a normal path into the location's URL (UTF-8, no "/" at the end: "sftp://me@host",
 * "s3://minio:9000/bucket") and the folder in it ("/" or "/a/b", UTF-8). */
bool rpath_split(const wchar_t *p, char *loc, int loc_cap, char *inner, int inner_cap);
/* The location's URL and a folder in it back to a path (the inverse of rpath_split). */
bool rpath_join(const char *loc, const char *inner, wchar_t *out, int cap);
/* Tests and captures: "test://" paths are remote too (ConquerorRemote.exe opens them only with --test-root). */
void rpath_allow_test(bool on);

#endif
