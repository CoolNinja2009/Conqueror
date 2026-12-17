/* hotkey.c: global hotkeys on Windows (plat_hotkey.h).
 *
 * RegisterHotKey with no window puts WM_HOTKEY in the message queue of the thread that registered the hotkey. So
 * one thread makes its message queue, registers and removes the hotkeys, and reads WM_HOTKEY. Other threads send
 * each add and remove to it with PostThreadMessageW and wait for the result. */
#include "win.h"
#include "../plat_hotkey.h"

#include <stdlib.h>

_Static_assert(PLAT_MOD_ALT == MOD_ALT && PLAT_MOD_CTRL == MOD_CONTROL && PLAT_MOD_SHIFT == MOD_SHIFT &&
               PLAT_MOD_WIN == MOD_WIN, "PLAT_MOD_ values are the MOD_ values");

#define HK_REQUEST (WM_APP + 1)       /* an add or a remove: the fields req_ of PlatHotkeys */
#define HK_MAX_ID 0xBFFF              /* RegisterHotKey: an application uses the ids 0 to 0xBFFF */

enum { HK_ADD = 1, HK_REMOVE = 2 };

struct PlatHotkeys {
    HANDLE thread;
    DWORD tid;
    void (*fired)(int id, void *ctx);
    void *ctx;
    SRWLOCK lock;                     /* one request at a time */
    HANDLE done;                      /* set by the thread when a request is done */
    int req_op, req_id;
    UINT req_mods, req_vk;
    DWORD req_err;
    int *ids;                         /* the registered ids: used only on the thread */
    int n_ids, cap_ids;
};

static UINT vk_of(uint32_t key) {
    if ((key >= PLAT_KEY_0 && key <= PLAT_KEY_9) || (key >= PLAT_KEY_A && key <= PLAT_KEY_Z)) return key;
    if (key >= PLAT_KEY_F1 && key <= PLAT_KEY_F24) return VK_F1 + (key - PLAT_KEY_F1);
    switch (key) {
    case PLAT_KEY_SPACE: return VK_SPACE;
    case PLAT_KEY_ENTER: return VK_RETURN;
    case PLAT_KEY_TAB: return VK_TAB;
    case PLAT_KEY_ESC: return VK_ESCAPE;
    case PLAT_KEY_INSERT: return VK_INSERT;
    case PLAT_KEY_DELETE: return VK_DELETE;
    case PLAT_KEY_HOME: return VK_HOME;
    case PLAT_KEY_END: return VK_END;
    case PLAT_KEY_PAGE_UP: return VK_PRIOR;
    case PLAT_KEY_PAGE_DOWN: return VK_NEXT;
    case PLAT_KEY_UP: return VK_UP;
    case PLAT_KEY_DOWN: return VK_DOWN;
    case PLAT_KEY_LEFT: return VK_LEFT;
    case PLAT_KEY_RIGHT: return VK_RIGHT;
    default: return 0;
    }
}

static int find_id(const PlatHotkeys *h, int id) {
    for (int i = 0; i < h->n_ids; i++)
        if (h->ids[i] == id) return i;
    return -1;
}

/* Does an add or a remove. Only on the hotkey thread. */
static DWORD do_request(PlatHotkeys *h, int op, int id, UINT mods, UINT vk) {
    int at = find_id(h, id);
    if (op == HK_ADD) {
        if (at >= 0) return ERROR_ALREADY_EXISTS;
        if (h->n_ids == h->cap_ids) {
            int cap = h->cap_ids ? h->cap_ids * 2 : 16;
            int *ids = realloc(h->ids, (size_t)cap * sizeof *ids);
            if (!ids) return ERROR_NOT_ENOUGH_MEMORY;
            h->ids = ids;
            h->cap_ids = cap;
        }
        if (!RegisterHotKey(NULL, id, mods | MOD_NOREPEAT, vk)) {
            DWORD err = GetLastError();
            return err ? err : ERROR_GEN_FAILURE;
        }
        h->ids[h->n_ids++] = id;
        return ERROR_SUCCESS;
    }
    if (at < 0) return ERROR_HOTKEY_NOT_REGISTERED;
    DWORD err = UnregisterHotKey(NULL, id) ? ERROR_SUCCESS : GetLastError();
    h->ids[at] = h->ids[--h->n_ids];
    return err;
}

static DWORD WINAPI hotkey_thread(void *arg) {
    PlatHotkeys *h = arg;
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);   /* makes the message queue of this thread */
    SetEvent(h->done);                                          /* the queue is ready */
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY && msg.hwnd == NULL) {
            if (h->fired) h->fired((int)msg.wParam, h->ctx);
        } else if (msg.message == HK_REQUEST && msg.hwnd == NULL) {
            h->req_err = do_request(h, h->req_op, h->req_id, h->req_mods, h->req_vk);
            SetEvent(h->done);
        }
    }
    for (int i = 0; i < h->n_ids; i++) UnregisterHotKey(NULL, h->ids[i]);
    h->n_ids = 0;
    return 0;
}

PlatHotkeys *plat_hotkeys_start(void (*fired)(int id, void *ctx), void *ctx) {
    PlatHotkeys *h = calloc(1, sizeof *h);
    if (!h) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    InitializeSRWLock(&h->lock);
    h->fired = fired;
    h->ctx = ctx;
    h->done = CreateEventW(NULL, FALSE, FALSE, NULL);
    h->thread = h->done ? CreateThread(NULL, 0, hotkey_thread, h, 0, &h->tid) : NULL;
    if (!h->thread) {
        DWORD err = GetLastError();
        if (h->done) CloseHandle(h->done);
        free(h);
        SetLastError(err);
        return NULL;
    }
    WaitForSingleObject(h->done, INFINITE);
    return h;
}

/* Gives the request to the hotkey thread and waits for its result. From fired (on the hotkey thread), it does the
 * request at once, without the lock: another thread can hold the lock and wait for this thread. */
static DWORD send_request(PlatHotkeys *h, int op, int id, UINT mods, UINT vk) {
    if (GetCurrentThreadId() == h->tid) return do_request(h, op, id, mods, vk);
    AcquireSRWLockExclusive(&h->lock);
    h->req_op = op;
    h->req_id = id;
    h->req_mods = mods;
    h->req_vk = vk;
    DWORD err;
    if (PostThreadMessageW(h->tid, HK_REQUEST, 0, 0)) {
        WaitForSingleObject(h->done, INFINITE);
        err = h->req_err;
    } else {
        err = GetLastError();
        if (!err) err = ERROR_GEN_FAILURE;
    }
    ReleaseSRWLockExclusive(&h->lock);
    return err;
}

PlatErr plat_hotkey_add(PlatHotkeys *h, int id, uint32_t mods, uint32_t key) {
    UINT vk = vk_of(key);
    if (!h || id < 0 || id > HK_MAX_ID || !vk || (mods & ~(uint32_t)(MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)))
        return PLAT_ERR_INVALID_PARAMETER;
    return send_request(h, HK_ADD, id, mods, vk);
}

PlatErr plat_hotkey_remove(PlatHotkeys *h, int id) {
    if (!h || id < 0 || id > HK_MAX_ID) return PLAT_ERR_INVALID_PARAMETER;
    return send_request(h, HK_REMOVE, id, 0, 0);
}

void plat_hotkeys_stop(PlatHotkeys *h) {
    if (!h) return;
    AcquireSRWLockExclusive(&h->lock);
    /* PostThreadMessageW fails only when the queue is full: try again for some time. */
    for (int i = 0; i < 100 && !PostThreadMessageW(h->tid, WM_QUIT, 0, 0); i++) Sleep(10);
    ReleaseSRWLockExclusive(&h->lock);
    WaitForSingleObject(h->thread, INFINITE);
    CloseHandle(h->thread);
    CloseHandle(h->done);
    free(h->ids);
    free(h);
}
