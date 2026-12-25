/* disks_engine_stub.c: a program in the place of partmove.exe and ssdclone.exe for tests/test_disks_admin.c. It opens no disk.
 *
 * It works with files in its own folder, because the helper gives it a clean environment:
 *   calls.log   gets one line for each start: the name of the program and all arguments, then the variables that the test wants
 *   plan.txt    the lines for a dry run
 *   apply.txt   the lines for an apply
 *   check.txt   the lines for `check` without --repair: the second part of the plan of a repair
 * With the name ConquerorDiskWrite.exe it is in the place of the disk writer: writer.log gets each line of its input, and its answers are in
 * identify-<number of the disk>.txt, write_plan.txt and write_apply.txt.
 * A line that starts with '@' is an order: @wait (until standard input ends), @line (one more line of the
 * input to the log), @exit N, @sleep MS, @delete-journal. */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One line of standard input goes to writer.log. False: the input ended. */
static int heard(const char *dir, char *line, size_t cap) {
    char path[1100];
    size_t n = 0;
    DWORD got = 0;
    while (n < cap - 1 && ReadFile(GetStdHandle(STD_INPUT_HANDLE), line + n, 1, &got, NULL) && got && line[n] != '\n') n++;
    line[n] = 0;
    snprintf(path, sizeof path, "%s\\writer.log", dir);
    FILE *f = fopen(path, "ab");
    if (f) { fprintf(f, "%s\n", line); fclose(f); }
    return got != 0;
}

int main(int argc, char **argv) {
    char dir[1024], path[1100];
    if (!GetModuleFileNameA(NULL, dir, sizeof dir)) return 90;
    char *name = strrchr(dir, '\\');
    if (!name) return 90;
    *name++ = 0;
    snprintf(path, sizeof path, "%s\\calls.log", dir);
    FILE *log = fopen(path, "ab");
    if (!log) return 91;
    int apply = 0, looks = argc > 1 && !strcmp(argv[1], "check");
    const char *journal = NULL;
    fprintf(log, "%s", name);
    for (int i = 1; i < argc; i++) {
        fprintf(log, " [%s]", argv[i]);
        if (!strcmp(argv[i], "--apply")) apply = 1;
        if (!strcmp(argv[i], "--repair")) looks = 0;
        if (!strcmp(argv[i], "--journal") && i + 1 < argc) journal = argv[i + 1];
    }
    const char *lang = getenv("DISK_MANAGE_LANG"), *root = getenv("SystemRoot"), *other = getenv("CONQUEROR_DISKS_FIXTURE");
    fprintf(log, "\nenv lang=%s root=%s leak=%s\n", lang ? lang : "", root ? "yes" : "no", other ? "yes" : "no");
    fclose(log);

    static char line_in[1 << 20];
    snprintf(path, sizeof path, "%s\\%s", dir, apply ? "apply.txt" : looks ? "check.txt" : "plan.txt");
    if (!_stricmp(name, "ConquerorDiskWrite.exe")) {
        if (!heard(dir, line_in, sizeof line_in)) return 93;
        const char *disk = strstr(line_in, "PhysicalDrive");
        if (strstr(line_in, "\"do\":\"identify\"")) snprintf(path, sizeof path, "%s\\identify-%d.txt", dir, disk ? atoi(disk + 13) : 0);
        else snprintf(path, sizeof path, "%s\\%s", dir, strstr(line_in, "\"do\":\"apply\"") ? "write_apply.txt" : "write_plan.txt");
    }
    FILE *f = fopen(path, "rb");
    if (!f) return 92;
    /* the file closes before the first order: the test can replace it while this program waits */
    static char all[200000];
    size_t n = fread(all, 1, sizeof all - 1, f);
    fclose(f);
    all[n] = 0;
    for (char *line = all, *after; *line; line = after) {
        char *end = strchr(line, '\n');
        after = end ? end + 1 : line + strlen(line);
        if (!strncmp(line, "@wait", 5)) {
            char c;
            DWORD got = 0;
            HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
            while (ReadFile(in, &c, 1, &got, NULL) && got) {}
        } else if (!strncmp(line, "@line", 5)) {
            heard(dir, line_in, sizeof line_in);
        } else if (!strncmp(line, "@exit", 5)) {
            fflush(stdout);
            return atoi(line + 5);
        } else if (!strncmp(line, "@sleep", 6)) {
            Sleep((DWORD)atoi(line + 6));
        } else if (!strncmp(line, "@delete-journal", 15)) {
            if (journal) DeleteFileA(journal);
        } else {
            fwrite(line, 1, (size_t)(after - line), stdout);
            fflush(stdout);
        }
    }
    return 0;
}
