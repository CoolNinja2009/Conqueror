/* time.c: clocks, dates and their text on POSIX systems (plat_time.h). */
#include "posix.h"

#include <langinfo.h>
#include <locale.h>
#include <sys/resource.h>
#include <time.h>

static uint64_t clock_ns(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint64_t plat_ticks_ms(void) { return clock_ns(CLOCK_MONOTONIC) / 1000000; }
uint64_t plat_perf_counter(void) { return clock_ns(CLOCK_MONOTONIC); }
uint64_t plat_perf_frequency(void) { return 1000000000ull; }

uint64_t px_filetime(int64_t sec, long nsec) {
    int64_t t = sec * (int64_t)PLAT_FILETIME_PER_SECOND + nsec / 100 + (int64_t)PLAT_FILETIME_UNIX_EPOCH;
    return t > 0 ? (uint64_t)t : 0;
}
void px_timespec(uint64_t ft, struct timespec *out) {
    int64_t t = (int64_t)ft - (int64_t)PLAT_FILETIME_UNIX_EPOCH, s = t / (int64_t)PLAT_FILETIME_PER_SECOND;
    int64_t rest = t % (int64_t)PLAT_FILETIME_PER_SECOND;
    if (rest < 0) { rest += (int64_t)PLAT_FILETIME_PER_SECOND; s--; }
    out->tv_sec = (time_t)s;
    out->tv_nsec = (long)(rest * 100);
}

uint64_t plat_time_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return px_filetime(t.tv_sec, t.tv_nsec);
}

static bool to_date(uint64_t ft, bool local, PlatDate *out) {
    struct timespec t;
    struct tm m;
    memset(out, 0, sizeof *out);
    if (!ft || ft > INT64_MAX) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    px_timespec(ft, &t);
    if (!(local ? localtime_r(&t.tv_sec, &m) : gmtime_r(&t.tv_sec, &m))) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    *out = (PlatDate){ m.tm_year + 1900, m.tm_mon + 1, m.tm_mday, m.tm_wday, m.tm_hour, m.tm_min, m.tm_sec, (int)(t.tv_nsec / 1000000) };
    return true;
}
bool plat_time_to_local(uint64_t ft, PlatDate *out) { return to_date(ft, true, out); }
bool plat_time_to_utc(uint64_t ft, PlatDate *out) { return to_date(ft, false, out); }

bool plat_time_local_ft(uint64_t utc, uint64_t *local) {
    struct timespec t;
    struct tm m;
    px_timespec(utc, &t);
    if (!utc || !localtime_r(&t.tv_sec, &m)) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    *local = (uint64_t)((int64_t)utc + (int64_t)m.tm_gmtoff * (int64_t)PLAT_FILETIME_PER_SECOND);
    return true;
}

static bool from_date(const PlatDate *d, bool local, uint64_t *ft) {
    static const int days[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = (d->year % 4 == 0 && d->year % 100 != 0) || d->year % 400 == 0;
    if (d->year < 1601 || d->year > 30827 || d->month < 1 || d->month > 12 || d->day < 1 || d->day > days[d->month - 1] ||
        (d->month == 2 && d->day == 29 && !leap) || d->hour < 0 || d->hour > 23 || d->minute < 0 || d->minute > 59 ||
        d->second < 0 || d->second > 59 || d->ms < 0 || d->ms > 999)
        return px_fail(PLAT_ERR_INVALID_PARAMETER);
    struct tm m = { .tm_year = d->year - 1900, .tm_mon = d->month - 1, .tm_mday = d->day, .tm_hour = d->hour,
                    .tm_min = d->minute, .tm_sec = d->second, .tm_isdst = -1 };
    int64_t s = local ? (int64_t)mktime(&m) : (int64_t)timegm(&m);
    *ft = px_filetime(s, (long)d->ms * 1000000);
    return *ft != 0;
}
bool plat_time_from_local(const PlatDate *d, uint64_t *ft) { return from_date(d, true, ft); }
bool plat_time_from_utc(const PlatDate *d, uint64_t *ft) { return from_date(d, false, ft); }

void plat_date_now(PlatDate *out) { plat_time_to_local(plat_time_now(), out); }

/* ---- the user's formats ---- */

static pthread_once_t once = PTHREAD_ONCE_INIT;
static locale_t user;            /* the date rules of the user, 0 for the "C" rules */
static bool half_day;            /* a clock with AM and PM */

static void load(void) {
    const char *l = getenv("LC_ALL");
    if (!l || !*l) l = getenv("LC_TIME");
    if (!l || !*l) l = getenv("LANG");
    if (!l || !*l || !strcmp(l, "C") || !strcmp(l, "POSIX") || !strncmp(l, "C.", 2)) return;
    user = newlocale(LC_TIME_MASK | LC_CTYPE_MASK, "", (locale_t)0);
    if (!user) return;
    if (strcmp(nl_langinfo_l(CODESET, user), "UTF-8")) { freelocale(user); user = (locale_t)0; return; }
    const char *t = nl_langinfo_l(T_FMT, user);
    half_day = strstr(t, "%r") || strstr(t, "%p") || strstr(t, "%I") || strstr(t, "%l");
}

static int put(char *out, int cap, const PlatDate *d, const char *fmt) {
    if (cap <= 0) return 0;
    struct tm m = { .tm_year = d->year - 1900, .tm_mon = d->month - 1, .tm_mday = d->day, .tm_wday = d->weekday,
                    .tm_hour = d->hour, .tm_min = d->minute, .tm_sec = d->second, .tm_isdst = -1 };
    size_t n = user ? strftime_l(out, (size_t)cap, fmt, &m, user) : strftime(out, (size_t)cap, fmt, &m);
    if (!n) out[0] = 0;
    return (int)n;
}

int plat_format_date(char *out, int cap, const PlatDate *d, PlatDateStyle style) {
    pthread_once(&once, load);
    PlatDate w = *d;
    /* the day of the week from the date */
    struct tm m = { .tm_year = d->year - 1900, .tm_mon = d->month - 1, .tm_mday = d->day, .tm_hour = 12 };
    time_t t = timegm(&m);
    if (gmtime_r(&t, &m)) w.weekday = m.tm_wday;
    switch (style) {
    case PLAT_DATE_LONG: return put(out, cap, &w, "%A, %-d %B %Y");
    case PLAT_DATE_YEAR_MONTH: return put(out, cap, &w, "%B %Y");
    default: {
        /* a year with four digits in the user's order */
        const char *f = user ? nl_langinfo_l(D_FMT, user) : "%Y-%m-%d";
        char own[64];
        int n = 0;
        for (; *f && n < 60; f++) {
            if (f[0] == '%' && f[1] == 'y') { own[n++] = '%'; own[n++] = 'Y'; f++; }
            else own[n++] = *f;
        }
        own[n] = 0;
        return put(out, cap, &w, own);
    }
    }
}

int plat_format_time(char *out, int cap, const PlatDate *d, bool seconds) {
    pthread_once(&once, load);
    if (half_day) return put(out, cap, d, seconds ? "%-I:%M:%S %p" : "%-I:%M %p");
    return put(out, cap, d, seconds ? "%H:%M:%S" : "%H:%M");
}

bool plat_process_times(uint64_t *created, uint64_t *kernel, uint64_t *own) {
    static uint64_t began;
    struct rusage r;
    if (!began) began = plat_time_now() - clock_ns(CLOCK_PROCESS_CPUTIME_ID) / 100;
    if (getrusage(RUSAGE_SELF, &r)) return px_errno();
    if (created) *created = began;
    if (kernel) *kernel = (uint64_t)r.ru_stime.tv_sec * PLAT_FILETIME_PER_SECOND + (uint64_t)r.ru_stime.tv_usec * 10;
    if (own) *own = (uint64_t)r.ru_utime.tv_sec * PLAT_FILETIME_PER_SECOND + (uint64_t)r.ru_utime.tv_usec * 10;
    return true;
}
