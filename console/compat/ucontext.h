/* forever360 xsdk stand-in: cellFiber.c switches host contexts with ucontext. xsdk has none, and Katamari Forever
 * uses no fibers, so these exist to compile and fail if called (the fiber calls then return an error). */
#ifndef F360_COMPAT_UCONTEXT_H
#define F360_COMPAT_UCONTEXT_H
#include <stddef.h>
#include <signal.h>   /* newlib's stack_t */
typedef struct ucontext { struct ucontext* uc_link; stack_t uc_stack; unsigned long long uc_regs[96]; } ucontext_t;
static inline int getcontext(ucontext_t* uc) { (void)uc; return -1; }
static inline int setcontext(const ucontext_t* uc) { (void)uc; return -1; }
static inline int swapcontext(ucontext_t* from, const ucontext_t* to) { (void)from; (void)to; return -1; }
static inline void makecontext(ucontext_t* uc, void (*fn)(void), int argc, ...) { (void)uc; (void)fn; (void)argc; }
#endif
