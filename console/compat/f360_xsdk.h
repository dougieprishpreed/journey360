/* forever360: force-included in every xsdk-built runtime source (-include). Names newlib or xsdk lack that the
 * ps3recomp runtime uses, each the smallest stand-in. */
#ifndef F360_XSDK_COMPAT_H
#define F360_XSDK_COMPAT_H
#include <time.h>
#include <setjmp.h>
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MSG_WAITALL
#define MSG_WAITALL 0x100
#endif
#ifndef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN 0x4000
#endif
#ifndef MADV_DONTNEED
#define MADV_DONTNEED 4
#endif
/* Giving pages back early is an optimization; xsdk returns them through munmap. */
#define madvise(addr, len, advice) ((void)(addr), (void)(len), (void)(advice), 0)
#define _setjmp(b) setjmp(b)
#define _longjmp(b, v) longjmp(b, v)
#define F360_NO_TM_GMTOFF 1
/* timegm: the UTC broken-down time as seconds since the epoch (newlib has none). */
static inline time_t f360_timegm(struct tm* t)
{
    static const int cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    long long y = 1900LL + t->tm_year, m = t->tm_mon;
    y += m / 12; m %= 12; if (m < 0) { m += 12; y--; }
    long long days = (y - 1970) * 365 + ((y - 1969) / 4) - ((y - 1901) / 100) + ((y - 1601) / 400) + cum[m] +
                     t->tm_mday - 1;
    if (m > 1 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) days++;
    return (time_t)(((days * 24 + t->tm_hour) * 60 + t->tm_min) * 60 + t->tm_sec);
}
#define timegm f360_timegm
#endif
