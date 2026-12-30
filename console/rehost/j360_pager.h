/* journey360: the guest memory pager (j360_pager.c) and the operations each platform gives it. */
#ifndef J360_PAGER_H
#define J360_PAGER_H
#include <stdint.h>

/* The platform's (platform/rehost_xsdk.c, platform/rehost_linux64.c), each on one 64 KB block of guest memory. `closed`:
 * the block's 4 KB pages (bit 0 the first) the draw engine's write tracking holds inaccessible. 0 when done. */
int      pgr_op_commit(uint32_t ea);                                  /* zero pages, readable and writable */
int      pgr_op_close(uint32_t ea);                                   /* no access */
int      pgr_op_open(uint32_t ea, uint32_t closed);                   /* access again, but for `closed` */
int      pgr_op_protect(uint32_t ea, uint32_t bytes, int noaccess);   /* pages inside one open block */
int      pgr_op_take(uint32_t ea, void* to);                          /* a closed block's bytes; closed before and after */
int      pgr_op_drop(uint32_t ea);                                    /* a block's memory given back */
int      pgr_op_fill(uint32_t ea, const void* from, uint32_t closed); /* a dropped block back whole, before any other
                                                                       * thread can see part of it; -1: no memory */
uint8_t* pgr_op_store(uint32_t bytes);                                /* address space for the packed blocks */
int      pgr_op_store_commit(uint32_t off, int on);                   /* one 64 KB piece of it */
uint32_t pgr_op_free_mb(void);
uint32_t pgr_op_ms(void);
void     pgr_op_sleep(unsigned ms);
void     pgr_op_log(const char* line);
void     pgr_op_thread(void);                                         /* the pager's thread, as it starts */
unsigned pgr_op_stats(char* to, unsigned bytes);                      /* added to the report's line */

void j360_pager_range(uint32_t lo, uint32_t hi, int committed);   /* guest memory it manages, whole 64 KB blocks */
int  j360_pager_store(void);           /* the packed blocks' address space, early: 0 when had */
int  j360_pager_start(void);           /* its thread; 0 when paging is on */
int  j360_pager_on(void);
int  j360_pager_managed(uint32_t ea);
int  j360_pager_present(uint32_t ea);  /* 1: the block holds memory (resident or packed), 0: not, -1: not managed */
int  j360_pager_fault(uint32_t ea, uint32_t* next);   /* see j360_pager.c */
int  j360_pager_rescue(uint32_t ea);   /* a fault nobody took: its page opened whoever closed it; 1: run it again */
int  j360_pager_commit(uint32_t ea, uint32_t bytes);
void j360_pager_free(uint32_t ea, uint32_t bytes);    /* the whole blocks inside */
int  j360_pager_protect(uint32_t ea, uint32_t bytes, int noaccess);
void j360_pager_pin(uint32_t ea, uint32_t bytes);     /* resident for the next 10 s at least: the kernel has it */
unsigned j360_pager_resident_kb(void); /* the blocks in memory and the store */
unsigned j360_pager_watch(char* to, unsigned bytes);   /* where it stands, for the watch file; takes no lock */
int  j360_pager_check(uint32_t ea);    /* a block taken out and back by hand, before the thread runs: 0 when it works */
int  j360_pager_room(uint32_t mb, uint32_t wait_ms);  /* 1 once `mb` MB are free */
#endif
