#ifndef _LOONGARCH64_LOCORE_H_
#define _LOONGARCH64_LOCORE_H_

#include <kern/sched_prim.h>
#include <stddef.h>

int copyin(const void *user, void *kernel, size_t size);
int copyout(const void *kernel, void *user, size_t size);

extern void call_continuation(continuation_t continuation) __attribute__((noreturn));
extern void loongarch_trap_entry(void);
struct loongarch64_float_state;
extern void loongarch_fpu_save(struct loongarch64_float_state *state);
extern void loongarch_fpu_load(const struct loongarch64_float_state *state);

#endif
