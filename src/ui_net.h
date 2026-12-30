/* ui_net.h: the Conqueror network in the UI (ui_net.c): setup, unlock, the password check, the network sheet, the
 * recovery file, restore and reset. ui_remote.c calls the life functions; ui_commands.c runs ui_net_open. */
#ifndef CONQUEROR_UI_NET_H
#define CONQUEROR_UI_NET_H

#include <stdbool.h>
#include <wchar.h>

void ui_net_init(void);
/* The question for the key at the start. ui_net_init asks, except while the profile panel waits (ui_profiles.c): then the
 * panel calls this when it closes. */
void ui_net_ask_start(void);
void ui_net_quit(void);                 /* after remote_quit: a waiting call ends then */
void ui_net_update(void);               /* each frame */
bool ui_net_sheet_open(void);
void ui_net_sheet(void);
void ui_net_side(void);                 /* the first row of the sidebar's Network section */
bool ui_net_unlocked(void);
/* :net [setup|unlock|lock|recovery|restore|reset]. NULL or "": the sheet that fits the state. */
void ui_net_open(const char *sub);
/* :send NAME [files]: NAME is the start of a paired computer's name. False, with a message, when it can't send. */
bool ui_net_send(const char *peer, const wchar_t *const *paths, int n);
bool ui_net_busy(void);                /* a network call runs: ui_net_send refuses then */
/* The name of a computer by its device ID, for "Send to NAME" while a drag is over it. */
const char *ui_net_peer_name(const char *device);
/* The device ID of a paired computer by its name (or the start of it), or NULL. */
const char *ui_net_peer_device(const char *name);
/* :net forget NAME */
bool ui_net_forget(const char *peer);
/* :net join [NAME] [CODE]: joins a share of a computer with a guest code. Without both, the join sheet opens. */
bool ui_net_join(const char *peer, const char *code);
/* :net add [ADDRESS]: adds a computer by its address. Without an address, the sheet opens. */
bool ui_net_add_address(const char *address);
/* :on NAME COMMAND, or "COMMAND @NAME": sends a command line to a paired computer. */
bool ui_net_command(const char *peer, const char *line);
/* A backup or disk job ended: the message goes to each paired computer with the switch of messages on. It does nothing
 * when the network is locked or no computer has the switch on. It does not block. */
void ui_net_notice(const char *text);
/* Playback of a video starts (ui_ops.c): watch progress from a peer that is newer than the progress here is taken
 * first, and the progress of this video goes to the peers with progress sync on. */
struct WatchKey;
void ui_net_progress_play(const struct WatchKey *k);
/* A video in a peer:// tab: the player gets it through a local stream. False when path is not a peer:// path. */
bool ui_net_play_peer(const wchar_t *path, int player_kind);

#endif
