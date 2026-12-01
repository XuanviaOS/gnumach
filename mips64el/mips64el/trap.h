#ifndef _MIPS64EL_TRAP_H_
#define _MIPS64EL_TRAP_H_

#include <kern/sched_prim.h>

struct mips64el_trap_frame;
void mips_trap(struct mips64el_trap_frame *, unsigned long, vm_offset_t);
vm_offset_t interrupted_pc(thread_t thread);

#endif
