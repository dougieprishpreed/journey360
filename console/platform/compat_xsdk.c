/* forever360: POSIX calls the ps3recomp runtime makes that xsdk's newlib lacks, over what xsdk has. */
#include <stdint.h>
#include <string.h>
#include <sys/times.h>
#include <time.h>
#include <unistd.h>

int usleep(useconds_t us)
{
    struct timespec t = { (time_t)(us / 1000000u), (long)(us % 1000000u) * 1000L }, rem;
    return nanosleep(&t, &rem);
}

int timespec_get(struct timespec* ts, int base)
{
    if (base != TIME_UTC || clock_gettime(CLOCK_REALTIME, ts)) return 0;
    return base;
}

clock_t times(struct tms* t)
{
    if (t) memset(t, 0, sizeof *t);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (clock_t)(now.tv_sec * 100 + now.tv_nsec / 10000000);
}

int gethostname(char* name, size_t len)
{
    if (!name || !len) return -1;
    strncpy(name, "xbox360", len);
    name[len - 1] = 0;
    return 0;
}
