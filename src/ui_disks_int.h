/* ui_disks_int.h: what the files of the Disks view share: ui_disks.c (the view, the page Disks, the changes), ui_disks_health.c (the page
 * Health), ui_disks_tools.c (the page Tools and the sheet of a tool) and ui_disks_watch.c (the messages). */
#ifndef CONQUEROR_UI_DISKS_INT_H
#define CONQUEROR_UI_DISKS_INT_H

#include "app.h"
#include "disks.h"
#include "disks_doc.h"
#include "disks_hist.h"
#include "disks_queue.h"
#include "disks_read.h"
#include "disk_images.h"
#include "disk_tasks.h"

#define ELL "\xE2\x80\xA6"
#define DOT "  \xC2\xB7  "
#define IC_SHIELD 0xEA18u
#define IC_USB 0xE88Eu
#ifdef _WIN32
#define T_ASK_RIGHTS "Windows asks for administrator rights once. They apply until you close Disks."
#else
#define T_ASK_RIGHTS "The system asks for your password once. It applies until you close Disks."
#endif

#define SHEET(idv, lbl, w) bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, \
    .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110), .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }) \
    bare_column(.id = BARE_ID(idv), .width = app.win.x < (w) + 24 ? app.win.x - 24 : (w), .padding = 22, .gap = 14, .radius = L.liquid ? 26.0f : 8.0f, \
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, \
                .shadow = L.float_shadow, .animate = L.ui)

typedef enum DkPage { DK_DISKS = 0, DK_COPY, DK_IMAGES, DK_BACKUP, DK_HEALTH, DK_TOOLS, DK_PAGES } DkPage;

/* ---- ui_disks.c ---- */

BareColor dk_alpha(BareColor c, int a);
void dk_text(const char *s, float size, BareColor c, bool strong);     /* one line */
void dk_para(const char *s, BareColor c);                              /* with line breaks */
void dk_label(const char *s);
bool dk_chip(BareId id, const char *s, const char *name, bool on, bool enabled, float w);
bool dk_choice(BareId id, uint32_t glyph, const char *name, const char *note, bool on, bool enabled);
BareBox dk_field_box(void);
void dk_join(char *line, size_t cap, const char *more);                /* with the middle dot */
BareColor dk_level_color(DiskLevel l);
bool dk_sample(void);
const DiskList *dk_list(void);                                         /* NULL before the first read */
const DiskInfo *dk_disk(void);                                         /* the selected disk, or NULL */
const DiskPartInfo *dk_part(void);                                     /* the selected partition, or NULL */
void dk_pick(int disk, uint64_t start);                                /* selects the disk and the segment at this place */
bool dk_change_open(void);                                             /* the sheet of a change is open */
void dk_refresh(void);                                                 /* reads the disks again */
void dk_page(DkPage page);
DkPage dk_page_now(void);
void dk_check(BareId id, const char *s, bool *on);                     /* a check box with its text */
/* A read for the view: from the disk, or made up for a capture. */
DiskRead *dk_read(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, bool admin);
/* ui_disks_saved.c: a copy of the partition table before a change. Read it with the plan, wait for it, then write it when the change starts */
void dk_table_read(const DiskInfo *d);
bool dk_table_waits(void);
void dk_table_write(char *out, size_t cap);                            /* out: lines for the log of the job, each after a line end */
void dk_table_forget(void);
bool dk_tables_folder(wchar_t *out, int cap);
bool dk_rights(void);                                                  /* a read with rights asks no question */
bool dk_write_rights(void);                                            /* a clone or a restore asks no question */

/* The parts of a sheet that changes a disk. tone: 0 plain, 1 it goes away, 2 new, 3 quiet. */
BareColor dk_well(void);
BareState dk_segment(const DiskInfo *d, const DiskSeg *g, BareId id, float h, bool sel, int tone, int index, int count, uint32_t salt);
void dk_bar(const DiskInfo *d, uint64_t start, int tone, bool all, uint32_t key);      /* a small picture. all: the tone is for all partitions */
void dk_loss_text(const DiskInfo *d, const DiskPartInfo *p, char *out, size_t cap);
void dk_loss_box(const char *line, const char *more);
BareState dk_word_field(BareId id, const DiskInfo *d, char *typed, size_t cap);
bool dk_start_button(BareId id, const char *s, bool danger, bool enabled);
bool dk_root_of(const char *mount, wchar_t *out);                         /* "D:\\" of a mount. out: 300 */
bool dk_can_write(const DiskInfo *d, char *why, size_t cap);           /* no other work of Conqueror needs this disk */
bool dk_reading(void);                                                 /* a read of the disks is in work */
uint32_t dk_list_serial(void);                                         /* goes up with each read of the disks that ended */
const char *dk_code_text(const char *code, const char *check, bool running);   /* the text of an error of a disk job */
bool dk_check_text(const DiskCheck *c, const char **out);
bool dk_notice(BareId id, uint32_t glyph, BareColor c, const char *s, const char *button);     /* a strip above the list. True: a click on its button */
void dk_planned_changed(void);                                         /* the list of planned changes is another one: the view shows it */
void dk_tank(float f, const char *title, const char *line, const char *left);

/* ---- ui_clone.c ---- */

bool dk_clone_cmd(int cmd, const char *arg);                        /* a command that opens its sheet for the selected disk. False: not one of them, or the sheet of ui_disks.c does it */
bool dk_clone_table(const DiskInfo *d, const char *file);      /* a saved partition table goes back to the disk. False: it can't start */
void dk_clone_image(const ImageInfo *i, const char *password, int part);      /* the restore of an image. part 0: the full disk */
void dk_clone_sheet(bool esc);
bool dk_clone_open(void);
bool dk_clone_runs(void);
void dk_clone_ask(void);                           /* the window closes during a job */
void dk_clone_card(void);                          /* the job in work, above each page */
void dk_clone_frame(void);
void dk_clone_quit(void);

int dk_more_tiles(void);                           /* the changes of ui_disks.c on the page Tools */
void dk_more_tile_run(int i, float w);

/* ---- ui_disks_spaces.c (storage pools, Windows) and ui_disks_iscsi.c (network disks): a sheet of their own ---- */

bool dk_pool_cmd(int cmd);                         /* false: another command */
bool dk_pool_open(void);
bool dk_pool_runs(void);
void dk_pool_sheet(bool esc);
void dk_pool_frame(void);
void dk_pool_quit(void);
bool dk_net_cmd(int cmd);
bool dk_net_open(void);
bool dk_net_runs(void);
void dk_net_sheet(bool esc);
void dk_net_frame(void);
void dk_net_quit(void);

/* ---- ui_disks_edit.c: what the user chooses for a change without a source. The sheet is the one of ui_clone.c ---- */

struct WriteAsk;
int dk_edit_op(int cmd);                           /* the WriteOp of a command, -1: none */
bool dk_edit_part(int op);                         /* it changes one partition */
bool dk_edit_can(int cmd, const DiskInfo *d, const DiskPartInfo *p, char *why, size_t cap);
void dk_edit_body(struct WriteAsk *a, float w);
void dk_change_tiles(float w, int cols);

/* ---- ui_disks_fix.c: repairs from the copies on the same disk. The sheet is the one of ui_clone.c ---- */

bool dk_fix_start(struct WriteAsk *a, const DiskInfo *d, const DiskPartInfo *p);      /* the first choice. False: the disk can't be a target */
bool dk_fix_basic(struct WriteAsk *a, const DiskInfo *d);      /* a dynamic disk becomes a basic one. False: the disk can't be a target */
void dk_fix_undo_file(struct WriteAsk *a);         /* sets a new file for the old sectors */
void dk_fix_body(struct WriteAsk *a);
void dk_fix_confirm(const struct WriteAsk *a);          /* what the repair does, and where the old sectors go */
void dk_clone_lost(const DiskInfo *d, uint64_t start, uint64_t length, const char *fs, const char *label);      /* ui_clone.c: a lost partition goes back into the table */

/* ---- ui_disks_media.c: an erase, and a stick that starts a PC. The sheet is the one of ui_clone.c too ---- */

int dk_media_op(int cmd);                          /* the WriteOp of a command, -1: none */
void dk_media_body(struct WriteAsk *a, float w, bool reading, bool *all);
void dk_media_file(const char *file);              /* the user chose a file: ui_clone.c reads it */
void dk_media_tiles(float w, int cols);
/* ui_disks_multi.c: a stick with several systems, and Windows on a USB disk */
struct JsonNode;
void dk_multi_body(struct WriteAsk *a, bool reading, bool *all);
void dk_multi_file(struct WriteAsk *a, const char *file);
char *dk_multi_args(struct WriteAsk *a);           /* for the read `media_info` of the next file, NULL: none. malloc */
void dk_multi_info(struct WriteAsk *a, const struct JsonNode *done);
void dk_disks_choice(struct WriteAsk *a, bool sticks, bool *all);

/* ---- ui_disks_recover.c: the rescue of a damaged disk, and the search for lost files ---- */

/* ---- ui_disks_start.c: how this PC starts ---- */

bool dk_start_cmd(int cmd);                        /* false: another command */
bool dk_start_open(void);
bool dk_start_runs(void);
void dk_start_sheet(bool esc);
void dk_start_frame(void);
void dk_start_quit(void);

/* ---- ui_disks_netboot.c: start PCs over the network (Windows). The server runs while its sheet is open ---- */

bool dk_netboot_cmd(int cmd);                      /* false: another command */
bool dk_netboot_open(void);
void dk_netboot_sheet(bool esc);
void dk_netboot_tiles(float w, int cols);
/* ---- ui_disks_pools.c (Linux): RAID, volume groups, Btrfs, ZFS and drives in a folder ---- */

bool dk_pools_cmd(int cmd);                        /* false: another command */
bool dk_pools_open(void);
bool dk_pools_runs(void);
void dk_pools_sheet(bool esc);
void dk_pools_frame(void);
void dk_pools_quit(void);
/* ---- ui_disks_bootmenu.c: the rescue system in the start menu of this PC (Windows) ---- */

bool dk_rmenu_cmd(int cmd);                        /* false: another command */
bool dk_rmenu_open(void);
bool dk_rmenu_runs(void);
void dk_rmenu_sheet(bool esc);
void dk_rmenu_frame(void);
void dk_rmenu_quit(void);
/* ---- ui_disks_newpc.c: a restored Windows for other hardware. ui_disks_start.c passes the calls on ---- */

bool dk_newpc_cmd(int cmd);
bool dk_newpc_open(void);
bool dk_newpc_runs(void);
void dk_newpc_sheet(bool esc);
void dk_newpc_frame(void);
void dk_newpc_quit(void);

/* ---- ui_disks_wipe.c ---- */

bool dk_wipe_cmd(int cmd);                         /* the free space of the selected drive. False: another command */
bool dk_wipe_open(void);
bool dk_wipe_runs(void);
void dk_wipe_ask(void);                            /* the window closes during an erase */
void dk_wipe_sheet(bool esc);
void dk_wipe_card(void);
void dk_wipe_tiles(float w, int cols);
void dk_wipe_frame(void);
void dk_wipe_quit(void);

bool dk_recover_cmd(int cmd, const char *file);    /* opens the sheet. False: not one of its commands */
void dk_recover_open(const char *file, const char *password);      /* file: an image, or NULL for the selected disk */
void dk_recover_sheet(bool esc);
bool dk_recover_shown(void);
bool dk_recover_runs(void);                        /* it copies files now */
void dk_recover_ask(void);                         /* the window closes during a rescue or a copy */
bool dk_recover_asks(void);
void dk_recover_ask_sheet(bool esc);
void dk_rescue_sheet(bool esc);
bool dk_rescue_open(void);
bool dk_rescue_runs(void);
bool dk_rescue_uses(const DiskInfo *d);
void dk_rescue_card(void);
void dk_recover_tiles(float w, int cols);
void dk_recover_frame(void);
void dk_recover_quit(void);

/* ---- ui_disks_list.c: the planned changes ---- */

const DiskQueue *dk_planned(void);
bool dk_planned_add(const DiskRequest *r);
bool dk_planned_show(void);                        /* opens the sheet. False: the list is empty */
void dk_planned_check(const DiskList *l);          /* the real disks: a list that does not fit any more goes away */
void dk_planned_sheet(bool esc);
bool dk_planned_open(void);
bool dk_planned_runs(void);
bool dk_planned_writes(void);                      /* a change is in work, not only a read between two of them */
void dk_planned_card(void);
void dk_planned_ask(void);                         /* the window closes during the run */
void dk_planned_frame(void);
void dk_planned_quit(void);

/* ---- ui_disks_guide.c ---- */

void dk_guide_show(const char *word);              /* "ssd", "failing", "full" or "sale" */
void dk_guide_sheet(bool esc);
bool dk_guide_open(void);
void dk_guide_tiles(float w, int cols);

/* ---- ui_disks_care.c: TRIM, the state, a folder, noise and power, the motor, defragmentation, the cache, compression, the Dev Drive ---- */

bool dk_part_files(const DiskInfo *d, const DiskPartInfo *p);      /* ui_images.c: the files of a partition, read without the system */
/* ui_disks_bitlocker.c (Windows), ui_disks_luks.c (Linux: the sheet Encryption) */
bool dk_bl_cmd(void);                              /* opens the sheet BitLocker of the selected drive. False: it can't open */
bool dk_bl_open(void);
void dk_bl_free(void);
void dk_bl_sheet(bool esc);
const char *dk_bl_why(const DiskInfo *d, const DiskPartInfo *p);      /* why the sheet can't open, or NULL */
void dk_format_encrypted(void);                    /* ui_disks.c, Linux: the sheet Format of the selected partition, with encryption on */

bool dk_is_care(int cmd);
bool dk_care_cmd(int cmd);                         /* opens the sheet. False: it can't open */
void dk_care_sheet(bool esc);
bool dk_care_open(void);
void dk_care_tiles(float w, int cols);
bool dk_tile(BareId id, uint32_t glyph, const char *name, const char *line, const char *why, bool shield, float w);               /* why: the reason why it is off, "" or NULL: it is on */
void dk_care_free(void);                           /* the sheet closes, unless a format is in work */
bool dk_care_writes(void);                         /* a format of a Dev Drive is in work */
void dk_care_quit(void);

/* ---- ui_disks_health.c ---- */

void dk_health_page(float w);
void dk_health_frame(bool shown);
void dk_health_free(void);

/* ---- ui_copies.c ---- */

void dk_copy_page(float w);
void dk_copy_sheet(bool esc);
bool dk_copy_open(void);                           /* a sheet of a copy is open */
void dk_copy_free(void);

/* ---- ui_images.c ---- */

void dk_images_page(float w);
void dk_image_sheet(bool esc);
bool dk_image_open(void);
void dk_image_free(void);
/* An image for a backup job. It shows on the page Images too. done gets the end: code is "" after a good one, and result is NULL after a failure. */
typedef void (*DkImageDone)(void *ctx, bool good, const char *code, const char *say, const JsonNode *result);
bool dk_image_task(const ImageAsk *a, DkImageDone done, void *ctx);      /* one at a time */
void dk_image_task_info(DiskReadInfo *i, char *line, size_t cap);
void dk_image_task_stop(void);

/* ---- ui_disks_tasks.c: the page Backup ---- */

void dk_backup_page(float w);
void dk_backup_sheet(bool esc);
bool dk_backup_open(void);
void dk_backup_free(void);
bool dk_backup_runs(void);
void dk_backup_frame(void);
void dk_backup_quit(void);
/* for ui_disks_off.c. start: 1 the job runs, 0 later, -1 it can't. state: 0 it runs, 1 good, -1 not good. why: a text for the user */
const DiskTasks *dk_backup_jobs(void);
int dk_backup_off_start(const char *id, char *why, size_t cap);
int dk_backup_off_state(char *why, size_t cap);
void dk_backup_off_progress(char *out, size_t cap);
void dk_backup_off_forget(void);                   /* no countdown of one job next to the one of the flow */
bool dk_backup_off_runs(void);                     /* a job of the kind "Before I turn off the PC" runs */

/* ---- ui_disks_off.c: "Back up, then turn off" ---- */

bool dk_off_active(void);
const char *dk_off_blocked(void);                  /* the reason why the PC must stay on now: a change of a disk, unsaved work or a copy. NULL: none */
bool dk_off_open(void);
void dk_off_sheet(bool esc);
void dk_off_frame(void);
void dk_off_quit(void);

/* ---- ui_disks_clonetrial.c: a copy of a disk starts in a virtual PC ---- */

bool dk_trial_show(const DiskInfo *d);             /* opens the sheet. d: the disk with the copy, or NULL */
bool dk_trial_open(void);
void dk_trial_sheet(bool esc);
void dk_trial_frame(void);
void dk_trial_quit(void);
void dk_trial_tiles(float w);                      /* the tile on the page Tools */

/* ---- ui_images_remote.c: an image to and from a remote location ---- */

bool dk_remote_show(const char *what);             /* opens the sheet. what: NULL, a file of an image to copy, or "get" */
bool dk_remote_open(void);
bool dk_remote_runs(void);
void dk_remote_sheet(bool esc);
void dk_remote_frame(void);
void dk_remote_quit(void);
void dk_image_show(const char *path);              /* ui_images.c: opens this image on the page Images */
/* ui_images.c: the virtual PC with this image. False: why tells the reason */
struct TrialAsk;
bool dk_image_trial(const struct TrialAsk *a, char *why, size_t cap);
bool dk_image_trial_runs(void);                    /* its thread works: a start, or the wait for the end */

/* ---- ui_disks_tools.c ---- */

void dk_tools_page(float w);
bool dk_tool_cmd(int cmd, const char *arg);        /* opens the sheet of a UC_DISKS_* tool. False: it is not a tool, or it can't open */
bool dk_is_tool(int cmd);
void dk_tool_sheet(bool esc);
bool dk_tool_open(void);
void dk_tool_frame(void);
void dk_tool_free(void);
void dk_picker(bool parts, float w);
/* Chips in as many rows as they need. of: the text of one, or NULL to leave it out. Returns the one that was clicked, or -1. */
int dk_chips(const char *id, const char *name, float w, int n, const char *(*of)(int, char *, size_t), int on);
                       /* the row that selects a disk, and one that selects a partition */
/* The document as rows of a scroll box: call it inside the box. top, h: what the box shows. */
void dk_doc(const DiskDoc *d, const char *id, float w, float top, float h);
void dk_doc_forget(void);                          /* a document changed */
bool dk_save_doc(const DiskDoc *d, const char *title, DocFormat f);
bool dk_save_doc_away(const DiskDoc *d, const char *title, DocFormat f, const char *not_on);      /* not_on: where the drive is open that must not have the file, "D:" or a folder */
const char *dk_fail_text(const char *code, const DiskInfo *d);

/* ---- ui_disks_watch.c ---- */

void dk_watch_list(const DiskList *l);             /* the view read the disks: the history and the messages */
void dk_watch_health(const DiskInfo *d, const DiskHealthPoint *p);     /* values that the disk itself gave */
void dk_watch_frame(void);
void dk_watch_quit(void);

#endif
