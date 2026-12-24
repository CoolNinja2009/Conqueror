/* test-text: as it is
 * test_disk_trial.c: the image of a disk in a virtual PC (src/disk_trial.c) with a false VirtualBox that remembers its calls. With
 * CONQUEROR_TRIAL_REAL=<image> it also runs the real one without a window. The image must switch the PC off by itself. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_trial.h"
#include "plat/plat_file.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

typedef struct Fake {
    char disk[8][700]; int n_disk;       /* the list of VirtualBox. A disk goes only when no other has it as its parent: the last one first */
    char state[20], calls[8000];
    bool there, locked; int fail_at, n;
    bool deleted_user, image_open;       /* what must never be true */
    const char *image;
} Fake;
static char dir[600], folder[700], image[700];

static bool exists(const char *p) { wchar_t *w = w_dup_u8(p); bool y = w && plat_attrs(w) != PLAT_ATTR_INVALID; free(w); return y; }
static bool locked(const char *p) { wchar_t *w = w_dup_u8(p); bool y = w && (plat_attrs(w) & PLAT_ATTR_READONLY); free(w); return y; }
static void put(const char *p) {
    wchar_t *w = w_dup_u8(p);
    PlatFile *f = plat_file_open(w, PLAT_CREATE_ALWAYS | PLAT_OPEN_WRITE);
    CHECK(f && plat_file_write_all(f, "disk", 4));
    plat_file_close(f);
    free(w);
}
static void w_delete(const char *p, bool on) { wchar_t *w = on ? w_dup_u8(p) : NULL; if (w) plat_delete_file(w); free(w); }
static int fake(void *ctx, const char *const *a, int n, char **out) {
    Fake *f = ctx;
    *out = calloc(1, 9000);
    for (int i = 0; i < n; i++) { strcat(f->calls, a[i]); strcat(f->calls, i + 1 < n ? " " : "\n"); }
    if (++f->n == f->fail_at) { strcpy(*out, "VBoxManage: error: It is broken\r\nVBoxManage: error: Details"); return 1; }
    if (!strcmp(a[0], "list")) for (int i = 0; i < f->n_disk; i++) sprintf(*out + strlen(*out), "UUID:           1\r\nLocation:       %s\r\n\r\n", f->disk[i]);
    if (!strcmp(a[0], "createvm")) f->there = true, strcpy(f->state, "poweroff");
    if (!strcmp(a[0], "startvm")) { CHECK(locked(f->image)); strcpy(f->state, "running"); }
    if (!strcmp(a[0], "createmedium")) {
        CHECK(locked(f->image));
        strcpy(f->disk[f->n_disk++], a[5]);
        strcpy(f->disk[f->n_disk++], a[3]);
        put(a[3]);
    }
    if (!strcmp(a[0], "discardstate")) strcpy(f->state, "poweroff");
    if (!strcmp(a[0], "showvminfo")) {
        if (!f->there) { strcpy(*out, "VBoxManage: error: Could not find a registered machine\nerror: Details: code VBOX_E_OBJECT_NOT_FOUND (0x80bb0001)"); return 1; }
        sprintf(*out, "name=\"x\"\r\nVMState=\"%s\"\r\nVMStateChangeTime=\"2\"\r\n", f->state);
    }
    if (!strcmp(a[0], "unregistervm")) {
        if (n > 2) f->deleted_user = true;
        if (f->locked) return 1;
        CHECK(!strcmp(f->state, "poweroff") || !strcmp(f->state, "aborted"));
        f->there = false;
    }
    if (!strcmp(a[0], "closemedium")) {
        int at = -1;
        for (int i = 0; i < f->n_disk; i++) if (!strcmp(f->disk[i], a[2])) at = i;
        if (n > 3 && strncmp(a[2], folder, strlen(folder))) f->deleted_user = true;
        if (at < 0) return 1;
        for (int i = at + 1; i < f->n_disk; i++) if (strstr(f->disk[i], folder)) return 1;      /* it has a child */
        w_delete(a[2], n > 3);
        memmove(f->disk[at], f->disk[at + 1], sizeof f->disk[0] * (size_t)(f->n_disk - at - 1));
        f->n_disk--;
    }
    return 0;
}
static Fake start(TrialAsk *a) {
    wchar_t tmp[500], *w;
    plat_temp_dir(tmp, 500);
    char *t = u8_dup_w(tmp);
    snprintf(dir, sizeof dir, "%s%cconqueror-trial-%u", t, PLAT_SEPC, plat_process_id());
    free(t);
    snprintf(folder, sizeof folder, "%s%ctrial", dir, PLAT_SEPC);
    snprintf(image, sizeof image, "%s%cB\xC3\xBCro.vhd", dir, PLAT_SEPC);
    w = w_dup_u8(dir);
    if (exists(dir)) plat_delete_tree_quiet(w);
    plat_make_dirs(w);
    free(w);
    put(image);
    *a = (TrialAsk){ .gpt = true, .windows = true, .memory_mb = 4096 };
    snprintf(a->image, sizeof a->image, "%s", image);
    return (Fake){ .image = image, .n_disk = 1, .disk = { "D:/Virtual PCs/Mine/Mine.vdi" } };
}
static void end(void) { wchar_t *w = w_dup_u8(dir); w_delete(image, true); if (!plat_remove_dir(w)) plat_delete_tree_quiet(w); free(w); CHECK(!exists(dir)); }
static void nothing_left(const Fake *f) {
    CHECK(!f->deleted_user);
    CHECK(exists(image) && !locked(image));
    CHECK(f->n_disk == 1);
    CHECK(!strcmp(f->disk[0], "D:/Virtual PCs/Mine/Mine.vdi"));
    CHECK(!f->there && !exists(folder));
}

TEST(a_trial_leaves_nothing) {
    TrialAsk a;
    Fake f = start(&a);
    char why[400];
    CHECK(trial_look(folder, fake, &f) == TRIAL_ASLEEP);
    CHECK(trial_open(&a, folder, fake, &f, why, sizeof why) && !why[0]);
    CHECK(strstr(f.calls, "--firmware efi --nic1 none") && strstr(f.calls, "--add sata") && strstr(f.calls, "--memory 4096"));
    CHECK(trial_look(folder, fake, &f) == TRIAL_RUNS);
    /* it runs: nothing goes, and there is no second one */
    int n = f.n_disk;
    CHECK(!trial_close(folder, fake, &f) && f.there && f.n_disk == n && locked(image));
    CHECK(!trial_open(&a, folder, fake, &f, why, sizeof why) && strstr(why, "runs already"));
    strcpy(f.state, "poweroff");
    f.locked = true;                         /* its window closes now */
    CHECK(!trial_close(folder, fake, &f) && locked(image));
    f.locked = false;
    CHECK(trial_close(folder, fake, &f));
    nothing_left(&f);
    end();
}
TEST(the_choices_of_a_trial) {
    TrialAsk a;
    Fake f = start(&a);
    char why[400];
    a.network = a.nvme = true;
    a.windows = false;
    CHECK(trial_open(&a, folder, fake, &f, why, sizeof why));
    CHECK(strstr(f.calls, "--nic1 nat") && strstr(f.calls, "--controller NVMe") && strstr(f.calls, "--ostype Linux_64"));
    /* the user saved the state, and made snapshots */
    snprintf(f.disk[f.n_disk++], sizeof f.disk[0], "%s%cx%cSnapshots%c{1}.vdi", folder, PLAT_SEPC, PLAT_SEPC, PLAT_SEPC);
    snprintf(f.disk[f.n_disk++], sizeof f.disk[0], "%s%cx%cSnapshots%c{2}.vdi", folder, PLAT_SEPC, PLAT_SEPC, PLAT_SEPC);
    strcpy(f.state, "saved");
    CHECK(trial_close(folder, fake, &f));
    nothing_left(&f);
    end();
}
/* A failure of each step, at the start and at the end, never deletes a file of the user, and the next call puts all in order. */
TEST(each_step_can_fail) {
    char why[400];
    for (int at = 1; at < 40; at++) {
        TrialAsk a;
        Fake f = start(&a);
        f.fail_at = at;
        bool ok = trial_open(&a, folder, fake, &f, why, sizeof why);
        if (!ok) CHECK(!strcmp(why, "VirtualBox says: It is broken"));
        else { strcpy(f.state, "aborted"); if (!trial_close(folder, fake, &f)) CHECK(locked(image)); }
        bool reached = f.n >= at;
        f.fail_at = 0;
        CHECK(trial_close(folder, fake, &f));
        nothing_left(&f);
        end();
        if (!reached) { CHECK(at > 10); return; }
    }
    CHECK(false);
}
TEST(files_that_a_trial_refuses) {
    TrialAsk a;
    Fake f = start(&a);
    char why[400];
    snprintf(f.disk[0], sizeof f.disk[0], "%s", image);          /* the disk of a virtual PC of the user */
    CHECK(!trial_open(&a, folder, fake, &f, why, sizeof why) && strstr(why, "uses this file already"));
    CHECK(!locked(image) && !exists(folder) && !strstr(f.calls, "create"));
    snprintf(a.image, sizeof a.image, "%s%cnone.vhd", dir, PLAT_SEPC);
    CHECK(!trial_open(&a, folder, fake, &f, why, sizeof why) && strstr(why, "find the image"));
    end();
    /* the end of a trial deletes the folder, so no image can be in it */
    f = start(&a);
    wchar_t *home = w_dup_u8(folder);
    plat_make_dirs(home);
    free(home);
    snprintf(a.image, sizeof a.image, "%s%cmine.vhd", folder, PLAT_SEPC);
    put(a.image);
    CHECK(!trial_open(&a, folder, fake, &f, why, sizeof why) && strstr(why, "different folder") && exists(a.image) && !locked(a.image));
    end();
    /* an image that was read-only before stays read-only */
    f = start(&a);
    wchar_t *w = w_dup_u8(image);
    plat_set_attrs(w, plat_attrs(w) | PLAT_ATTR_READONLY);
    CHECK(trial_open(&a, folder, fake, &f, why, sizeof why));
    strcpy(f.state, "poweroff");
    CHECK(trial_close(folder, fake, &f) && locked(image));
    plat_set_attrs(w, plat_attrs(w) & ~PLAT_ATTR_READONLY);
    free(w);
    end();
    ImageInfo i = { .format = IMAGE_VHD, .files = 1 };
    CHECK(trial_format(&i) == TRIAL_YES);
    i.files = 3;
    CHECK(trial_format(&i) == TRIAL_PARTS);
    i.format = IMAGE_VHDX;
    CHECK(trial_format(&i) == TRIAL_CONVERT);
    i.has_parent = true;
    CHECK(trial_format(&i) == TRIAL_CHAIN);
}
TEST(the_text_of_virtualbox) {
    CHECK(trial_state_of(0, "a=\"1\"\nVMState=\"stopping\"\n") == TRIAL_RUNS);
    CHECK(trial_state_of(0, "VMStateChangeTime=\"1\"\n") == TRIAL_UNKNOWN);
    CHECK(trial_state_of(1, "error: no access") == TRIAL_UNKNOWN);
    CHECK(trial_state_of(-1, NULL) == TRIAL_UNKNOWN);
    CHECK(trial_disk_known("Location:       /a/b//c.vdi\n", "/a//b/c.vdi") && !trial_disk_known("Location:       /a/bc.vdi\n", "/a/b/c.vdi"));
    CHECK(!trial_disk_known("Location:       D:/ab.vdi\n", "D:/a.vdi") && trial_disk_known("Location:       D:/ab.vdi", "D:/ab.vdi"));
#ifdef _WIN32
    CHECK(trial_disk_known("Location:       d:\\AB.vdi\r\n", "D:\\ab.vdi"));
#endif
}
TEST(the_real_virtualbox) {
    const char *real = getenv("CONQUEROR_TRIAL_REAL");
    if (!real) { printf("CONQUEROR_TRIAL_REAL is not set\n"); return; }
    TrialAsk a;
    start(&a);
    wchar_t *from = w_dup_u8(real), *to = w_dup_u8(image);
    PlatFile *f = plat_file_open(from, PLAT_OPEN_READ | PLAT_SHARE_READ);
    uint32_t size = 0, more = 0;
    char *before = malloc(64u << 20), *after = malloc(64u << 20), why[400];
    CHECK(f && plat_file_read(f, before, 64u << 20, &size) && size);
    plat_file_close(f);
    f = plat_file_open(to, PLAT_CREATE_ALWAYS | PLAT_OPEN_WRITE);
    CHECK(f && plat_file_write_all(f, before, size));
    plat_file_close(f);
    a.gpt = false;
    a.memory_mb = 64;
    plat_env_set(PL("CONQUEROR_TRIAL_HIDDEN"), PL("1"));
    bool ok = trial_open(&a, folder, trial_run_real, NULL, why, sizeof why);
    if (!ok) printf("%s\n", why);
    CHECK(ok);
    bool closed = false;
    for (int i = 0; i < 100 && !(closed = trial_close(folder, trial_run_real, NULL)); i++) plat_sleep(200);
    CHECK(closed);
    CHECK(exists(image) && !locked(image) && !exists(folder));
    f = plat_file_open(to, PLAT_OPEN_READ | PLAT_SHARE_READ);
    CHECK(plat_file_read(f, after, 64u << 20, &more) && more == size && !memcmp(before, after, size));
    plat_file_close(f);
    char *out = NULL;
    CHECK(!trial_run_real(NULL, (const char *const[]){ "list", "hdds" }, 2, &out) && !trial_disk_known(out, image) && !strstr(out ? out : "", "conqueror-trial"));
    free(out);
    CHECK(!trial_run_real(NULL, (const char *const[]){ "list", "vms" }, 2, &out) && !strstr(out ? out : "", "Conqueror trial"));
    free(out);
    free(before);
    free(after);
    free(from);
    free(to);
    end();
}

int main(void) {
    RUN(a_trial_leaves_nothing);
    RUN(the_choices_of_a_trial);
    RUN(each_step_can_fail);
    RUN(files_that_a_trial_refuses);
    RUN(the_text_of_virtualbox);
    RUN(the_real_virtualbox);
    return TEST_EXIT();
}
