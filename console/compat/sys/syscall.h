/* forever360 xsdk stand-in: the runtime's win32_compat.h asks for syscall(SYS_gettid). xsdk has no syscall();
 * a thread id from pthread_self is what GetCurrentThreadId needs (a stable number per thread). */
#ifndef F360_COMPAT_SYS_SYSCALL_H
#define F360_COMPAT_SYS_SYSCALL_H
#include <pthread.h>
#define SYS_gettid 0
static inline long f360_syscall_gettid(void) { return (long)(unsigned long)pthread_self(); }
#define syscall(n, ...) ((n) == SYS_gettid ? f360_syscall_gettid() : -1L)
#endif
