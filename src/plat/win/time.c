/* time.c: clocks and dates on Windows (plat_time.h). */
#include "win.h"

uint64_t plat_ticks_ms(void) { return GetTickCount64(); }

uint64_t plat_perf_counter(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
}

uint64_t plat_perf_frequency(void) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
}

uint64_t plat_time_now(void) {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return win_ft(ft);
}

static void from_st(const SYSTEMTIME *st, PlatDate *d) {
    d->year = st->wYear; d->month = st->wMonth; d->day = st->wDay; d->weekday = st->wDayOfWeek;
    d->hour = st->wHour; d->minute = st->wMinute; d->second = st->wSecond; d->ms = st->wMilliseconds;
}

static SYSTEMTIME to_st(const PlatDate *d) {
    SYSTEMTIME st = { (WORD)d->year, (WORD)d->month, (WORD)d->weekday, (WORD)d->day,
                      (WORD)d->hour, (WORD)d->minute, (WORD)d->second, (WORD)d->ms };
    return st;
}

bool plat_time_to_utc(uint64_t filetime, PlatDate *out) {
    FILETIME ft = win_to_ft(filetime);
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&ft, &st)) return false;
    from_st(&st, out);
    return true;
}

bool plat_time_from_utc(const PlatDate *utc, uint64_t *filetime) {
    SYSTEMTIME st = to_st(utc);
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    *filetime = win_ft(ft);
    return true;
}

/* Through the bias in effect now (FileTimeToLocalFileTime), as Conqueror has always shown times. */
bool plat_time_to_local(uint64_t filetime, PlatDate *out) {
    FILETIME ft = win_to_ft(filetime), local;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return false;
    from_st(&st, out);
    return true;
}

bool plat_time_local_ft(uint64_t utc, uint64_t *local) {
    FILETIME ft = win_to_ft(utc), l;
    if (!FileTimeToLocalFileTime(&ft, &l)) return false;
    *local = win_ft(l);
    return true;
}

/* Through the time zone rules of that date (TzSpecificLocalTimeToSystemTime). */
bool plat_time_from_local(const PlatDate *local, uint64_t *filetime) {
    SYSTEMTIME st = to_st(local), utc;
    FILETIME ft;
    if (!TzSpecificLocalTimeToSystemTime(NULL, &st, &utc) || !SystemTimeToFileTime(&utc, &ft)) return false;
    *filetime = win_ft(ft);
    return true;
}

void plat_date_now(PlatDate *out) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    from_st(&st, out);
}

static int to_u8(const wchar_t *w, char *out, int cap) {
    if (cap <= 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    if (n <= 0) { out[0] = 0; return 0; }
    return n - 1;
}

int plat_format_date(char *out, int cap, const PlatDate *d, PlatDateStyle style) {
    SYSTEMTIME st = to_st(d);
    wchar_t w[128];
    DWORD flags = style == PLAT_DATE_LONG ? DATE_LONGDATE : style == PLAT_DATE_YEAR_MONTH ? DATE_YEARMONTH : DATE_SHORTDATE;
    if (cap > 0) out[0] = 0;
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, flags, &st, NULL, w, 128, NULL)) return 0;
    return to_u8(w, out, cap);
}

int plat_format_time(char *out, int cap, const PlatDate *d, bool seconds) {
    SYSTEMTIME st = to_st(d);
    wchar_t w[64];
    if (cap > 0) out[0] = 0;
    if (!GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, seconds ? 0 : TIME_NOSECONDS, &st, NULL, w, 64)) return 0;
    return to_u8(w, out, cap);
}

bool plat_process_times(uint64_t *created, uint64_t *kernel, uint64_t *user) {
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return false;
    if (created) *created = win_ft(c);
    if (kernel) *kernel = win_ft(k);
    if (user) *user = win_ft(u);
    return true;
}
