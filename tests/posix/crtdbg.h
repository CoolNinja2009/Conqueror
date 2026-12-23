/* crtdbg.h: the checks for memory that stays, with the numbers of glibc. A build with the address sanitizer is more exact. */
#include <malloc.h>

#include "win.h"

typedef struct _CrtMemState { size_t used; } _CrtMemState;
#define _CrtMemCheckpoint(s) ((s)->used = mallinfo2().uordblks)
#define _CrtMemDifference(d, a, b) ((d)->used = (b)->used > (a)->used ? (b)->used - (a)->used : 0, (d)->used > 16384)
#define _CrtMemDumpStatistics(d) printf("  %zu bytes stay\n", (d)->used)
#define _CrtSetReportMode(a, b) ((void)0)
#define _CrtSetReportFile(a, b) ((void)0)
