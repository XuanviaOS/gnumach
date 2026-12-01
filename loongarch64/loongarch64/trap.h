#ifndef _LOONGARCH64_TRAP_H_
#define _LOONGARCH64_TRAP_H_

#include <kern/sched_prim.h>

struct loongarch64_trap_frame;
void loongarch_trap(struct loongarch64_trap_frame *, unsigned long, vm_offset_t);
vm_offset_t interrupted_pc(thread_t thread);

#endif
