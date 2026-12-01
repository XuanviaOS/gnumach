#ifndef _MIPS64EL_LOCORE_H_
#define _MIPS64EL_LOCORE_H_

#include <kern/sched_prim.h>
#include <stddef.h>

int copyin(const void *user, void *kernel, size_t size);
int copyout(const void *kernel, void *user, size_t size);

extern void call_continuation(continuation_t continuation) __attribute__((noreturn));
struct mips64el_float_state;
extern void mips_fpu_save(struct mips64el_float_state *state);
extern void mips_fpu_load(const struct mips64el_float_state *state);
extern void mips_exception_vectors(void);

#endif
