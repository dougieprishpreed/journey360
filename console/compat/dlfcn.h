/* forever360 xsdk stand-in: the runtime's win32_backtrace.h names symbols with dladdr. xsdk images are static and
 * carry no dynamic symbol table, so dladdr answers nothing (the crash reports print raw addresses). */
#ifndef F360_COMPAT_DLFCN_H
#define F360_COMPAT_DLFCN_H
typedef struct { const char* dli_fname; void* dli_fbase; const char* dli_sname; void* dli_saddr; } Dl_info;
static inline int dladdr(const void* addr, Dl_info* info) { (void)addr; (void)info; return 0; }
#endif
