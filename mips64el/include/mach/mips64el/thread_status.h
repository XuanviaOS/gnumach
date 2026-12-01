#ifndef _MACH_MIPS64EL_THREAD_STATUS_H_
#define _MACH_MIPS64EL_THREAD_STATUS_H_

#include <mach/machine/vm_types.h>

#define MIPS64EL_THREAD_STATE 1
#define MIPS64EL_FLOAT_STATE 2

struct mips64el_thread_state {
  uint64_t x[32];
  uint64_t lo;
  uint64_t hi;
  uint64_t pc;
  uint64_t userlocal;
};

#define MIPS64EL_THREAD_STATE_COUNT \
  (sizeof(struct mips64el_thread_state) / sizeof(natural_t))

struct mips64el_float_state {
  uint64_t f[32];
  uint32_t fcsr;
  uint32_t reserved;
};

#define MIPS64EL_FLOAT_STATE_COUNT \
  (sizeof(struct mips64el_float_state) / sizeof(natural_t))

#endif
