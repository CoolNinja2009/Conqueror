/* plugins.h: plugins (PRODUCT_SPEC "Workspaces, plugins and portable mode"; docs/plans/m14-workspaces.md, section 3).
 * No Bare, no Win32.
 *
 * A plugin is a folder in <state folder>\plugins with plugin.json (the manifest) and its .lua scripts, and an optional
 * plugin.sig. plugins_load reads all files of each plugin one time and keeps the bytes: a script runs from these bytes,
 * and the digest (the SHA-256 of the list of the files and their hashes) names exactly this set of bytes. Trust is for
 * one digest ("Trust this version"), for a signing key ("Trust the publisher"), or for a plugin that :plugin new made.
 * A plugin runs only when it is trusted. The review sheet, the dry run of a plugin command and the run log are the ones
 * of automation (ui_rules.c), so plugins and rules have the same review rules.
 *
 * All functions are for the UI thread. The trust state is in the database (migration 15, db_call). */
#ifndef CONQUEROR_PLUGINS_H
#define CONQUEROR_PLUGINS_H

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

#define PLUGIN_MAX 64
#define PLUGIN_FILES_MAX 32
#define PLUGIN_MANIFEST_MAX (64 * 1024)
#define PLUGIN_CMD_MAX 16
#define PLUGIN_COL_MAX 4
#define PLUGIN_PREV_MAX 8
#define PLUGIN_SIDE_MAX 4
#define PLUGIN_EXT_MAX 8
#define PLUGIN_ID_MAX 33              /* 2 to 32 characters a-z, 0-9 and -, and the NUL */
#define PLUGIN_SCRIPT_NAME 65

typedef enum PluginState {
    PLUGIN_NEEDS_REVIEW,              /* no trust for this digest */
    PLUGIN_TRUSTED,                   /* the user trusts this digest */
    PLUGIN_PUBLISHER,                 /* the signature is good and the user trusts its key */
    PLUGIN_CREATED,                   /* :plugin new made it */
    PLUGIN_OFF,                       /* the user chose Keep off or Turn off for this digest */
    PLUGIN_BAD_SIGNATURE,             /* plugin.sig is there and does not match the files */
    PLUGIN_ERROR,                     /* the manifest or a file has an error */
} PluginState;

typedef struct PluginFile { char name[PLUGIN_SCRIPT_NAME]; char *text; size_t len; } PluginFile;
typedef struct PluginCommand { char word[33], label[81], help[201], script[PLUGIN_SCRIPT_NAME]; } PluginCommand;
typedef struct PluginColumn { char name[41], script[PLUGIN_SCRIPT_NAME]; float width; } PluginColumn;
typedef struct PluginPreviewer { char ext[PLUGIN_EXT_MAX][16]; int next; char script[PLUGIN_SCRIPT_NAME]; } PluginPreviewer;
typedef struct PluginSide { char label[61], script[PLUGIN_SCRIPT_NAME]; } PluginSide;

typedef struct Plugin {
    char id[PLUGIN_ID_MAX];
    char name[81], version[25], publisher[81], description[301];
    char folder_name[260];            /* the name of the folder in the plugins folder (UTF-8) */
    PluginCommand cmd[PLUGIN_CMD_MAX];
    int ncmd;
    PluginColumn col[PLUGIN_COL_MAX];
    int ncol;
    PluginPreviewer prev[PLUGIN_PREV_MAX];
    int nprev;
    PluginSide side[PLUGIN_SIDE_MAX];
    int nside;
    PluginFile files[PLUGIN_FILES_MAX];   /* plugin.json and the .lua files, in name order (no case) */
    int nfiles;
    char digest[65];                  /* hex; "" when the files could not be read */
    bool has_sig, sig_ok;             /* plugin.sig is there; and it matches the digest */
    char sig_publisher[81];
    char sig_key[100];                /* base64 of the 64-byte public key */
    bool key_trusted;
    PluginState state;
    char error[300];                  /* PLUGIN_ERROR, PLUGIN_BAD_SIGNATURE: the reason */
} Plugin;

/* Parses a manifest into p (the fields of the manifest only). False with a sentence in err. Tests call it. */
bool plugins_parse_manifest(const char *text, size_t len, Plugin *p, char *err, int cap);
/* True when the name is a good script name: 1 to 64 bytes, ends in .lua, no \ / : or "..". */
bool plugins_script_name_ok(const char *name);

/* The digest of a list of files (name, bytes): the SHA-256 of "<name lower case>\t<size>\t<sha-256 hex>\n" for each
 * file, in the order of the lower-case names. out: 64 hex digits and a NUL. False when a hash fails. */
bool plugins_digest(const PluginFile *files, int n, char out[65]);
/* Checks plugin.sig text against a digest. publisher (81 bytes) and key (100 bytes) get its fields (can be NULL).
 * Returns true when the signature of the key over the 64 hex digits of the digest is good. */
bool plugins_check_sig(const char *sig_text, size_t len, const char *digest, char *publisher, char *key);
/* base64 (RFC 4648), for keys and signatures. Returns the decoded length, -1 when the text is not base64 or is too long. */
int  plugins_base64_decode(const char *text, unsigned char *out, int cap);
int  plugins_base64_encode(const unsigned char *data, int n, char *out, int cap);

/* Reads the plugins folder (made when it is not there) and the trust state. taken (can be NULL) is true for a word
 * that is a command of Conqueror already: a plugin with that id has an error. Returns the number of plugins. */
int  plugins_load(const wchar_t *folder, bool (*taken)(const char *word));
void plugins_free(void);
const wchar_t *plugins_folder(void);
int  plugins_count(void);
const Plugin *plugins_at(int i);
const Plugin *plugins_find(const char *id);
bool plugins_runs(const Plugin *p);   /* trusted, trusted publisher or made here */
const char *plugins_state_word(PluginState s);   /* "Needs review", "Trusted", ... */

/* The bytes of a script of the loaded set (the bytes of the digest), or NULL. */
const char *plugins_script(const Plugin *p, const char *name, size_t *len);

/* Trust. digest must be the digest of the plugin now (the one that the review sheet showed); else nothing changes and
 * the function returns false. publisher: trust the key of a good signature, so later versions with a good signature
 * of the same key run too. */
bool plugins_trust(const char *id, const char *digest, bool publisher);
bool plugins_turn_off(const char *id, const char *digest);
/* :plugin new: marks the digest as made here. */
bool plugins_mark_created(const char *id, const char *digest);
/* Removes the trust of a key. */
bool plugins_forget_publisher(const char *key);

/* The dry run of a plugin command: true when the user ran this digest of the command before. */
bool plugins_accepted(const char *id, const char *word, const char *digest);
void plugins_accept(const char *id, const char *word, const char *digest);

/* Writes a sample plugin (plugin.json and four scripts) into <folder>\<id>. False with a sentence in why when the
 * id is bad or the folder is there. The caller loads again and marks it created. */
bool plugins_write_sample(const wchar_t *folder, const char *id, char *why, int cap);
/* True when an id is good: 2 to 32 characters a-z, 0-9 and -, starting with a letter. */
bool plugins_id_ok(const char *id);

#endif
