/* persona.h: the "What you are" classifier. A scan of the files of the user gives a raw profile (PersonaRaw): file
 * counts by group, words in names, words in commit subjects, installed programs and some ratios. A small
 * network gives each title ("Programmer", "Prototyper", "Binge watcher", ...) a share from that profile.
 *
 * The titles, the groups, the words and the training data come from tools/persona/spec.py. tools/persona/train.py
 * writes persona_table.h and persona_weights.h. This file has the pure part: no Bare, no platform calls, no threads.
 * persona_scan.c reads the disk. ui_persona.c shows the result. All work is local: nothing leaves the computer. */
#ifndef CONQUEROR_PERSONA_H
#define CONQUEROR_PERSONA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The raw profile. The arrays have persona_groups(), persona_words(), persona_cwords(), persona_apps() and
 * persona_scalars() values. The scanner fills it with the persona_add_* functions, then calls persona_finish. */
typedef struct PersonaRaw {
    double *gc, *gb;      /* each file group: the count of files, and their size in MB */
    double *nw;           /* each name word: the count of names that have it */
    double *cw;           /* each commit word: the count of subjects that have it */
    double *ap;           /* each program: 0 not there, 0.25 installed, 0.6 used in the last year, 1 used in the last 60 days.
                           * Without data about the use of programs (Linux) an installed program has 1. */
    double *ed, *od;      /* each file group: on how many days of the last year files of it changed, or were opened */
    double *sc;           /* the scalars (see SCALARS in spec.py) */
    /* sums that persona_finish makes scalars from */
    double files, mb, dirs, depth_sum, flat, old, recent, dated, code, tests;
    double commits_all, commits, ai, conv, merge, lazy, subj_chars, night, weekend;
    double uses;          /* how many program starts the scan knows of */
    struct PersonaDays *days;   /* which days had a change or an opening (persona.c) */
} PersonaRaw;

PersonaRaw *persona_raw_new(void);
void        persona_raw_free(PersonaRaw *r);

int persona_titles(void);
int persona_groups(void);
int persona_words(void);
int persona_cwords(void);
int persona_apps(void);
int persona_scalars(void);
int persona_inputs(void);

const char *persona_title_id(int t);         /* "prototyper" */
const char *persona_title_name(int t);       /* "Prototyper" */
const char *persona_title_blurb(int t);      /* one sentence about the title */
const char *persona_title_category(int t);   /* "Code and technology" */
bool        persona_title_rude(int t);
int         persona_title_find(const char *id);   /* -1 when no title has this id */
const char *persona_group_label(int g);       /* "Python files" */
int         persona_group_find(const char *label);   /* -1 when no group has this label */
int         persona_scalar_find(const char *id);  /* "desktop", "downloads", "watched", ...; -1 when none */

/* ---- what the scanner calls ------------------------------------------------------------------------------- */

typedef enum PersonaDirKind {
    PERSONA_DIR_READ,        /* read the folder */
    PERSONA_DIR_SKIP,        /* system and cache folders: do not read and do not count */
    PERSONA_DIR_COUNTED,     /* persona_add_dir counted it in a group (node_modules, .claude): do not read */
    PERSONA_DIR_GAMES,       /* a game library: each subfolder is one game (persona_add_game): do not read */
} PersonaDirKind;

/* What to do with a folder of this name (UTF-8, any capitals). parent is the name of its parent ("" at a root). */
PersonaDirKind persona_dir_kind(const char *name, const char *parent);
/* Counts one folder: its name words, a date in its name, and its group for PERSONA_DIR_COUNTED. */
void persona_add_dir(PersonaRaw *r, const char *name);
/* Counts one file. name: UTF-8, any capitals. age_days: days since the last change. depth: folders between the scan
 * root and the file. flat: the file is directly in Desktop, Downloads, Documents, Pictures, Music or Videos. */
/* Returns the group of the file for persona_add_use, -1 when it has none. */
int  persona_add_file(PersonaRaw *r, const char *name, uint64_t bytes, double age_days, int depth, bool flat);
/* When a file of this group (-1: no group) changed or came to this disk, and when it was last opened after that, in days
 * before the scan (-1: not known). The count is of different days, not of files: 10,000 samples that came in one
 * download are one day, and a year of work on ten files is many days. A day on which a large part of the disk was opened is the
 * work of a backup or an indexer, and persona_finish does not count its openings. */
void persona_add_use(PersonaRaw *r, int group, double changed_days, double opened_days);
/* A file that the user opened, from the list of recent files of the system. */
void persona_add_open(PersonaRaw *r, const char *name, double age_days);
/* True for a program or a library (.exe, .dll): the scanner uses it to find the folder of an installed program. */
bool persona_is_exe(const char *name);
bool persona_is_dll(const char *name);
void persona_add_program_dir(PersonaRaw *r);          /* a folder with one installed program */
void persona_add_game(PersonaRaw *r);                 /* one installed game */
/* One installed program, from the name of a Start menu shortcut or a Program Files folder. */
void persona_add_app(PersonaRaw *r, const char *name, bool shortcut);
/* One start of a program: the name of its shortcut, its .exe or its app ID, and how long ago the last start was. */
void persona_use_app(PersonaRaw *r, const char *name, double age_days);
void persona_add_repo(PersonaRaw *r);                 /* one repository with work of the user (not a clone) */
void persona_add_project(PersonaRaw *r);              /* one folder with a software project of the user */
/* True for a file that is at the top of a software project (package.json, CMakeLists.txt, CLAUDE.md, a .sln, ...). */
bool persona_is_project_file(const char *name);
bool persona_is_code(int group);                      /* a group of source files */
/* One commit. hour: 0..23 local time of the author, -1 when not known. weekday: 1 (Monday) to 7, 0 when not known.
 * own: the user made it. body can be NULL. age_days: -1 when not known. */
void persona_add_commit(PersonaRaw *r, const char *subject, const char *body, int hour, int weekday, bool own, double age_days);
/* Sets one scalar that the scanner measures itself: "desktop", "downloads", "watched", "watchdone", "drives". */
void persona_set(PersonaRaw *r, const char *scalar, double value);
/* After the last persona_add_*: makes the scalars from the sums. */
void persona_finish(PersonaRaw *r);

/* ---- the result ------------------------------------------------------------------------------------------------ */

/* The inputs of the network from a finished profile. x has persona_inputs() values, each 0..1. */
void persona_features(const PersonaRaw *r, float *x);
/* The share of each title, 0..1; the sum is 1. shares has persona_titles() values. rude false: the rude titles get 0
 * and the other titles share their part. */
void persona_classify(const PersonaRaw *r, float *shares, bool rude);
/* As persona_classify, and also tells for each title if it applies to the user at all, 0..1 (0.5 and more: it
 * applies). The shares divide 100% between the titles, so a second hobby has a small share; this value does not
 * divide. applies has persona_titles() values and can be NULL. A rude title gets 0 when rude is false. */
void persona_classify_all(const PersonaRaw *r, float *shares, float *applies, bool rude);
/* The reasons for a title, as short lines ("1,204 Python files"). They have counts, words and program names only,
 * never a file name. Returns the number of lines, at most max. */
int persona_evidence(const PersonaRaw *r, int title, char lines[][112], int max);

/* The finished profile as text, to keep between runs, and back. The text starts with a signature of the tables: a
 * profile from other tables does not load. Free the text with free(). */
char *persona_raw_save(const PersonaRaw *r);
bool  persona_raw_load(PersonaRaw *r, const char *text);

#endif
