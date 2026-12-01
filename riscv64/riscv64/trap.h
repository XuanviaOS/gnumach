#ifndef _RISCV64_TRAP_H_
#define _RISCV64_TRAP_H_

#include <kern/sched_prim.h>

struct riscv64_trap_frame;
void riscv_trap(struct riscv64_trap_frame *, unsigned long, vm_offset_t);
vm_offset_t interrupted_pc(thread_t thread);

#endif
