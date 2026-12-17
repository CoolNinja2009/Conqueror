/* plat_time.h: clocks, dates and their local text (see plat_base.h).
 *
 * A "file time" is Conqueror's time stamp everywhere: 100-nanosecond intervals since 1 January 1601, UTC (the
 * Windows FILETIME as one 64-bit number). 0 means "not known". */
#ifndef CONQUEROR_PLAT_TIME_H
#define CONQUEROR_PLAT_TIME_H

#include "plat_base.h"

#define PLAT_FILETIME_PER_MS 10000ull
#define PLAT_FILETIME_PER_SECOND 10000000ull
#define PLAT_FILETIME_UNIX_EPOCH 116444736000000000ull   /* 1 January 1970 as a file time */

uint64_t plat_ticks_ms(void);          /* milliseconds since the system started; never goes back */
uint64_t plat_perf_counter(void);      /* the high-resolution counter */
uint64_t plat_perf_frequency(void);    /* its counts per second */
uint64_t plat_time_now(void);          /* the time now, as a file time (precise) */

typedef struct PlatDate {
    int year, month, day;              /* month 1-12, day 1-31 */
    int weekday;                       /* 0 = Sunday */
    int hour, minute, second, ms;
} PlatDate;

/* A file time as a date in the user's time zone with the bias in effect now (FileTimeToLocalFileTime). */
bool plat_time_to_local(uint64_t filetime, PlatDate *out);
/* The same shift as a file time number: UTC to local. */
bool plat_time_local_ft(uint64_t utc, uint64_t *local);
/* A local date back to a file time, with the time zone rules of that date (TzSpecificLocalTimeToSystemTime). */
bool plat_time_from_local(const PlatDate *local, uint64_t *filetime);
/* The same in UTC. */
bool plat_time_to_utc(uint64_t filetime, PlatDate *out);
bool plat_time_from_utc(const PlatDate *utc, uint64_t *filetime);
/* The local date now. */
void plat_date_now(PlatDate *out);

/* A date or a time in the user's format, in UTF-8. Returns the length, 0 on failure. */
typedef enum PlatDateStyle { PLAT_DATE_SHORT, PLAT_DATE_LONG, PLAT_DATE_YEAR_MONTH } PlatDateStyle;
int plat_format_date(char *out, int cap, const PlatDate *d, PlatDateStyle style);
int plat_format_time(char *out, int cap, const PlatDate *d, bool seconds);

/* CPU time that this process used so far, as file-time intervals (kernel and user). */
bool plat_process_times(uint64_t *created, uint64_t *kernel, uint64_t *user);

#endif
