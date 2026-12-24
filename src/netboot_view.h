/* netboot_view.h: the model of "Start PCs over the network" (docs/notes/netboot-protocol.md): it reads the answers of
 * ConquerorRemote. The text of an answer has one item in each line and tabs between the fields. No UI here. */
#ifndef CONQUEROR_NETBOOT_VIEW_H
#define CONQUEROR_NETBOOT_VIEW_H

#include <stdbool.h>

#define NETBOOT_ADAPTERS_MAX 16
#define NETBOOT_PCS_MAX 64

typedef struct NetbootAdapter { char ip[20]; char name[120]; bool usable; } NetbootAdapter;
typedef struct NetbootAdapters { NetbootAdapter a[NETBOOT_ADAPTERS_MAX]; int n; } NetbootAdapters;

typedef enum NetbootPcState { NB_PC_START = 0, NB_PC_NOT_UEFI, NB_PC_LOAD, NB_PC_ASK, NB_PC_ALLOWED, NB_PC_IMAGE } NetbootPcState;
typedef struct NetbootPc { char ip[20]; char mac[20]; NetbootPcState state; unsigned long long sent; } NetbootPc;
typedef struct NetbootStatus {
    bool on;
    char ip[20];
    char image[200];        /* "": the server gives no disk image */
    NetbootPc pc[NETBOOT_PCS_MAX];
    int n;
} NetbootStatus;

void netboot_adapters(const char *text, NetbootAdapters *out);
void netboot_status(const char *text, NetbootStatus *out);
/* What a PC does, for the list. */
const char *netboot_pc_text(NetbootPcState s);
/* True for 6 digits, with or without spaces. */
bool netboot_code_ok(const char *code);
/* True when a PC waits for its code. */
bool netboot_asks(const NetbootStatus *s);

#endif
