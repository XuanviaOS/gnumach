#ifndef _RISCV64_LOCORE_H_
#define _RISCV64_LOCORE_H_

#include <kern/sched_prim.h>
#include <stddef.h>

int copyin(const void *user, void *kernel, size_t size);
int copyout(const void *kernel, void *user, size_t size);

extern void call_continuation(continuation_t continuation) __attribute__((noreturn));
extern void riscv_trap_entry(void);
struct riscv64_float_state;
extern void riscv_fpu_save(struct riscv64_float_state *state);
extern void riscv_fpu_load(const struct riscv64_float_state *state);

#endif
