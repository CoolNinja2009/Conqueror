/* ui_net.h: the Conqueror network in the UI (ui_net.c): setup, unlock, the password check, the network sheet, the
 * recovery file, restore and reset. ui_remote.c calls the life functions; ui_commands.c runs ui_net_open. */
#ifndef CONQUEROR_UI_NET_H
#define CONQUEROR_UI_NET_H

#include <stdbool.h>
#include <wchar.h>

void ui_net_init(void);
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
/* The name of a computer by its device ID, for "Send to NAME" while a drag is over it. */
const char *ui_net_peer_name(const char *device);
/* :net forget NAME */
bool ui_net_forget(const char *peer);

#endif
