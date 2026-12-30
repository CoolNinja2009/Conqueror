/* clean_stub.c: a test program in the place of ravager.exe for tests/test_clean_run.c (clean_run_set_exe). It moves
 * nothing and reads no folder: it only prints JSON lines of the Ravager protocol (version 1).
 *
 * The variable CLEAN_STUB selects the behaviour, and CLEAN_STUB_MARK names a marker file that the stub writes to:
 *   scan (default)   hello, two safe candidates (s1, s2), done; exit 0
 *   scan, "slow"     hello, then one candidate each 100 ms for 60 s (the test stops it)
 *   scan, "nodone"   hello, one candidate, no done line; exit 0
 *   scan, "wrongver" a hello of version 2, then done; exit 0
 *   scan, "baddata"  an error line with why bad_data_dir; exit 1
 *   clean --dry-run  hello, would_clean for s1 and s2, done; exit 0
 *   clean            hello, cleaned for s1 (with bin_path), then a wait for the end of standard input. At the end it
 *                    appends "eof" to the marker file, prints kept/cancelled for s2 and done with stopped:true; exit 3
 *   "admin" (dry run)  hello, would_clean for s1, kept/needs_admin for s2, done; exit 0
 *   "admin" (clean)    the same as clean, and the marker file gets the number of lines of the --from file first
 *   "files"          scan, dry run and clean print the files scan, dry1, dry2 (from the second dry run) and clean of the
 *                    folder CLEAN_STUB_DIR, for tools/test_workflows.py; exit 0
 *   feedback ...     appends "feedback <decision>" to the marker file, prints a feedback line; exit 0. With
 *                    "slowqueue" it waits 400 ms first
 *   feedback list    prints nothing; exit 0
 * With the option --removed, the marker file also gets "removed <command> <app>". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include "posix/win.h"
#endif

#ifdef _MSC_VER
/* Mode "lateexit": the lines go out while the process ends. Windows already gives the exit code then, as for the last flush of a C program
 * whose runtime is a DLL. */
static int late;
static void NTAPI at_detach(void *h, DWORD why, void *x) {
    static const char L[] = "{\"v\":1,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"0\",\"rules\":\"x\"}\n"
                            "{\"v\":1,\"type\":\"done\",\"candidates\":0,\"skipped\":0}\n";
    DWORD put;
    (void)h; (void)x;
    if (why != DLL_PROCESS_DETACH || !late) return;
    Sleep(150);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), L, sizeof L - 1, &put, NULL);
}
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:stub_tls")
#pragma const_seg(".CRT$XLB")
extern const PIMAGE_TLS_CALLBACK stub_tls;
const PIMAGE_TLS_CALLBACK stub_tls = at_detach;
#pragma const_seg()
#endif

static void out(const char *line) {
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static void mark(const char *text) {
    const char *f = getenv("CLEAN_STUB_MARK");
    if (!f || !*f) return;
    FILE *m = fopen(f, "ab");
    if (!m) return;
    fprintf(m, "%s\n", text);
    fclose(m);
}

static const char HELLO[] = "{\"v\":1,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"0.0.0-stub\",\"rules\":\"stub\"}";

static void candidate(const char *id) {
    char l[512];
    snprintf(l, sizeof l, "{\"v\":1,\"type\":\"candidate\",\"id\":\"%s\",\"path\":\"C:\\\\stub\\\\%s\",\"kind\":\"dir\","
                          "\"size\":100,\"group\":\"safe\",\"category\":\"build\",\"blocked_by\":[]}", id, id);
    out(l);
}

static int has_arg(int argc, char **argv, const char *a) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], a)) return 1;
    return 0;
}

int main(int argc, char **argv) {
    const char *mode = getenv("CLEAN_STUB");
    if (!mode) mode = "";
    if (argc < 2) return 1;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--removed")) {
            char l[300];
            snprintf(l, sizeof l, "removed %s %.200s", argv[1], argv[i + 1]);
            mark(l);
        }
    if (!strcmp(mode, "files") && (!strcmp(argv[1], "scan") || !strcmp(argv[1], "clean"))) {
        const char *dir = getenv("CLEAN_STUB_DIR");
        char l[2048];
        int dry = has_arg(argc, argv, "--dry-run"), second = 0;
        snprintf(l, sizeof l, "%s%s%s", argv[1], dry ? " dry" : "", has_arg(argc, argv, "--delete-safe") ? " delete-safe" : has_arg(argc, argv, "--delete-made") ? " delete-made" : "");
        mark(l);
        snprintf(l, sizeof l, "%s/dry1.used", dir ? dir : ".");
        FILE *f = dry ? fopen(l, "rb") : NULL;
        if (f) { second = 1; fclose(f); }
        else if (dry && (f = fopen(l, "wb")) != NULL) fclose(f);
        snprintf(l, sizeof l, "%s/%s", dir ? dir : ".", dry ? second ? "dry2" : "dry1" : argv[1]);
        if (!(f = fopen(l, "rb"))) return 1;
        const char *ms = getenv("CLEAN_STUB_LINE_MS");   /* a slow program: a wait after each line */
        while (fgets(l, sizeof l, f)) {
            fputs(l, stdout);
            if (ms) { fflush(stdout); Sleep((DWORD)atoi(ms)); }
        }
        fclose(f);
        return 0;
    }
#ifdef _MSC_VER
    if (!strcmp(mode, "lateexit")) { late = 1; return 0; }
#endif
    if (!strcmp(argv[1], "scan")) {
        if (!strcmp(mode, "baddata")) {
            out("{\"v\":1,\"type\":\"error\",\"why\":\"bad_data_dir\",\"error\":\"RAVAGER_DATA_DIR is not absolute\"}");
            return 1;
        }
        if (!strcmp(mode, "wrongver")) {
            out("{\"v\":2,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"9.0.0\"}");
            out("{\"v\":2,\"type\":\"done\",\"candidates\":0}");
            return 0;
        }
        out(HELLO);
        if (!strcmp(mode, "slow")) {
            for (int i = 0; i < 600; i++) {
                char id[32];
                snprintf(id, sizeof id, "slow%d", i);
                candidate(id);
                Sleep(100);
            }
            out("{\"v\":1,\"type\":\"done\",\"candidates\":600}");
            return 0;
        }
        candidate("s1");
        if (!strcmp(mode, "nodone")) return 0;
        candidate("s2");
        out("{\"v\":1,\"type\":\"done\",\"candidates\":2,\"skipped\":0}");
        return 0;
    }
    if (!strcmp(argv[1], "clean")) {
        out(HELLO);
        if (has_arg(argc, argv, "--dry-run")) {
            out("{\"v\":1,\"type\":\"clean\",\"id\":\"s1\",\"path\":\"C:\\\\stub\\\\s1\",\"result\":\"would_clean\",\"size\":100}");
            if (!strcmp(mode, "admin")) {
                out("{\"v\":1,\"type\":\"clean\",\"id\":\"s2\",\"path\":\"C:\\\\stub\\\\s2\",\"result\":\"kept\",\"why\":\"needs_admin\",\"size\":100}");
                out("{\"v\":1,\"type\":\"done\",\"dry_run\":true,\"cleaned\":0,\"would_clean\":1,\"kept\":1}");
                return 0;
            }
            out("{\"v\":1,\"type\":\"clean\",\"id\":\"s2\",\"path\":\"C:\\\\stub\\\\s2\",\"result\":\"would_clean\",\"size\":100}");
            out("{\"v\":1,\"type\":\"done\",\"dry_run\":true,\"cleaned\":0,\"would_clean\":2,\"kept\":0}");
            return 0;
        }
        if (!has_arg(argc, argv, "--stdin-cancel")) return 1;
        if (!strcmp(mode, "admin")) {
            char l[512];
            int n = 0;
            FILE *f = NULL;
            for (int i = 1; i + 1 < argc; i++)
                if (!strcmp(argv[i], "--from")) f = fopen(argv[i + 1], "rb");
            while (f && fgets(l, sizeof l, f)) n += strchr(l, '\n') != NULL;
            if (f) fclose(f);
            const char *data = getenv("RAVAGER_DATA_DIR");
            snprintf(l, sizeof l, "lines %d data %s", n, data && *data ? "yes" : "no");
            mark(l);
        }
        out("{\"v\":1,\"type\":\"clean\",\"id\":\"s1\",\"path\":\"C:\\\\stub\\\\s1\",\"result\":\"cleaned\",\"size\":100,"
            "\"bin_path\":\"C:\\\\$Recycle.Bin\\\\S-1-5-21-0\\\\$RSTUB1\"}");
        char buf[256];
        DWORD got;
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        while (ReadFile(in, buf, sizeof buf, &got, NULL) && got > 0) {}
        mark("eof");
        out("{\"v\":1,\"type\":\"clean\",\"id\":\"s2\",\"path\":\"C:\\\\stub\\\\s2\",\"result\":\"kept\",\"why\":\"cancelled\"}");
        out("{\"v\":1,\"type\":\"done\",\"dry_run\":false,\"cleaned\":1,\"would_clean\":0,\"kept\":1,\"stopped\":true}");
        return 3;
    }
    if (!strcmp(argv[1], "feedback")) {
        if (argc > 2 && !strcmp(argv[2], "list")) return 0;
        if (!strcmp(mode, "slowqueue")) Sleep(400);
        char l[256];
        snprintf(l, sizeof l, "feedback %s", argc > 2 ? argv[2] : "");
        mark(l);
        out("{\"v\":1,\"type\":\"feedback\",\"decision\":\"keep\",\"path\":\"C:\\\\stub\\\\x\",\"rule\":\"\",\"app\":\"\","
            "\"category\":\"\",\"group\":\"\"}");
        return 0;
    }
    return 1;
}
