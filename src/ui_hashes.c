/* ui_hashes.c: the Hashes sheet. It shows the name and size of one file, then its MD5, SHA-1 and SHA-256, each with
 * Copy. A file of 512 MB or less starts at once; a larger file shows Compute first, because the job reads all of
 * the file. While the job runs, the sheet shows the progress and Cancel. A field takes a pasted hash and shows
 * "Matches SHA-256" or "No match". The job runs on its own thread (hashes.c); app_wake shows its progress. */
#include "app.h"
#include "ui_hashes.h"
#include "hashes.h"
#include "util.h"
#include "plat/plat_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AT_ONCE (512ull * 1024 * 1024)   /* a larger file waits for Compute */

static struct {
    bool open;
    wchar_t *path;
    char name[NAME_MAX_U8];
    uint64_t size;
    HashJob *job;
    bool cancelled;           /* Cancel was clicked: Compute shows again */
    char pasted[256];
    double copied_at;         /* the time of the last Copy, for "Copied" */
    int copied;               /* the kind that was copied */
} H;

bool ui_hashes_open(void) { return H.open; }

static void stop(void) {
    hash_job_free(H.job);   /* cancels the job and waits for its thread */
    H.job = NULL;
}

static void close_sheet(void) {
    stop();
    free(H.path);
    H.path = NULL;
    H.open = false;
}

void ui_hashes_quit(void) { close_sheet(); }

static void start(void) {
    stop();
    H.cancelled = false;
    H.job = hash_job_start(H.path, app_wake);
    if (!H.job) app_toast("Couldn't start the hashes");
}

bool ui_hashes_run(const wchar_t *path) {
    if (!path || !*path) {
        app_toast("Select a file first");
        return false;
    }
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    PlatStat st;
    if (!plat_stat(api, &st)) {
        app_toast("Couldn't find the file");
        return false;
    }
    if (st.attrs & PLAT_ATTR_DIRECTORY) {
        app_toast("Hashes are for files. Select a file.");
        return false;
    }
    close_sheet();
    H.path = w_dup(path);
    if (!H.path) return false;
    u8_from_w(H.name, sizeof H.name, path_leaf(path), -1);
    H.size = st.size;
    H.pasted[0] = 0;
    H.copied_at = -10;
    H.open = true;
    if (H.size <= AT_ONCE) start();
    return true;
}

static void text(const char *s, float size, BareColor c) {
    bare_text(s, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow);
}

static void hash_row(int k, const char *hex) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .height = 30) {
        bare_row(.width = 64) {
            bare_text(hash_names[k], .font = app.font, .size = 13, .color = L.muted, .nowrap = true);
        }
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(hex, .font = BARE_MONO, .size = 12, .color = L.text, .nowrap = true);
        }
        bool fresh = H.copied == k && bare_time() - H.copied_at < 1.5;
        if (ui_button(BARE_IDI("hash_copy", (uint32_t)k), fresh ? IC_CHECK : IC_COPY, fresh ? "Copied" : "Copy", true, false).clicked) {
            bare_set_clipboard(hex);
            H.copied = k;
            H.copied_at = bare_time();
            bare_wake_in(1.6f);
        }
    }
}

static void progress(uint64_t done, uint64_t total) {
    float f = total ? (float)((double)done / (double)total) : 0.0f;
    if (f > 1) f = 1;
    char a[32], b[32], line[96];
    fmt_size(a, sizeof a, done);
    fmt_size(b, sizeof b, total);
    snprintf(line, sizeof line, "%d%%  (%s of %s)", (int)(f * 100), a, b);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .height = 6, .radius = 3, .color = L.field) {
            bare_box(.width = BARE_PERCENT(f * 100), .height = 6, .radius = 3, .color = L.accent);
        }
        bare_text(line, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
        if (ui_button(BARE_ID("hash_cancel"), IC_CLOSE, "Cancel", true, false).clicked) {
            stop();
            H.cancelled = true;
        }
    }
}

static void check_view(const char *const hex[HASH_KINDS], bool ready) {
    bare_column(.width = BARE_GROW, .gap = 4) {
        text("Compare with a hash", 12, L.muted);
        BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                        .border_color = L.field_border };
        bare_input(H.pasted, sizeof H.pasted, .id = BARE_ID("hash_paste"), .style = &box, .width = BARE_GROW,
                   .caret = L.accent, .placeholder = "Paste a hash", .label = "Compare with a hash");
        int r = H.pasted[0] ? hash_check(H.pasted, hex) : -3;
        char line[64];
        BareColor c = L.muted;
        uint32_t icon = 0;
        line[0] = 0;
        if (r == -3) {}   /* nothing pasted */
        else if (r == -2) snprintf(line, sizeof line, "This isn't an MD5, SHA-1 or SHA-256 hash");
        else if (!ready) snprintf(line, sizeof line, "The hashes aren't ready yet");
        else if (r < 0) { snprintf(line, sizeof line, "No match"); c = L.danger; icon = IC_WARN; }
        else { snprintf(line, sizeof line, "Matches %s", hash_names[r]); c = L.good; icon = IC_CHECK; }
        if (line[0]) bare_row(.gap = 6, .align = BARE_CENTER, .height = 22) {
            if (icon) ui_icon(icon, 13, c);
            bare_text(line, .font = app.font, .size = 13, .weight = icon ? BARE_SEMIBOLD : BARE_REGULAR, .color = c, .nowrap = true);
        }
    }
}

void ui_hashes_sheet(void) {
    if (!H.open) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        close_sheet();
        return;
    }
    uint64_t done = 0, total = H.size;
    HashJobState st = H.job ? hash_job_state(H.job, &done, &total) : HASH_JOB_CANCELLED;
    bool ready = H.job && st == HASH_JOB_DONE;
    const char *hex[HASH_KINDS] = { "", "", "" };
    if (ready)
        for (int k = 0; k < HASH_KINDS; k++) hex[k] = hash_job_hex(H.job, k);

    bare_stack(.id = BARE_ID("hash_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Hashes" }, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("hash_sheet"), .width = 740, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_LOCK, 18, L.accent);
                bare_text("Hashes", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            }
            char size[32], line[NAME_MAX_U8 + 48];
            fmt_size(size, sizeof size, H.size);
            snprintf(line, sizeof line, "%s  \xC2\xB7  %s", H.name, size);
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(line, .font = app.font, .size = 13, .color = L.text, .nowrap = true);
            }
            if (!H.job) {
                snprintf(line, sizeof line, H.cancelled ? "You stopped the hashes. Compute reads the file again from the start."
                                                        : "This file is %s. To compute the hashes, Conqueror reads all of it.", size);
                text(line, 13, L.muted);
                bare_row(.width = BARE_GROW, .justify = BARE_END) {
                    if (ui_button(BARE_ID("hash_compute"), IC_REFRESH, "Compute", true, true).clicked) start();
                }
            } else if (st == HASH_JOB_RUNNING) {
                progress(done, total);
            } else if (st == HASH_JOB_FAILED) {
                bare_row(.gap = 6, .align = BARE_CENTER) {
                    ui_icon(IC_WARN, 13, L.danger);
                    text(hash_job_error(H.job), 13, L.danger);
                }
                bare_row(.width = BARE_GROW, .justify = BARE_END) {
                    if (ui_button(BARE_ID("hash_again"), IC_REFRESH, "Try again", true, false).clicked) start();
                }
            } else if (ready) {
                bare_column(.width = BARE_GROW, .gap = 2) {
                    for (int k = 0; k < HASH_KINDS; k++) hash_row(k, hex[k]);
                }
            }
            check_view(hex, ready);
            bare_row(.width = BARE_GROW, .justify = BARE_END) {
                if (ui_button(BARE_ID("hash_close"), 0, "Close", true, ready).clicked) close_sheet();
            }
        }
    }
}
