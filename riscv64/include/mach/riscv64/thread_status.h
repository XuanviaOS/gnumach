#ifndef _MACH_RISCV64_THREAD_STATUS_H_
#define _MACH_RISCV64_THREAD_STATUS_H_

#include <mach/machine/vm_types.h>

#define RISCV64_THREAD_STATE 1
#define RISCV64_FLOAT_STATE 2

struct riscv64_thread_state {
  uint64_t x[32];
  uint64_t pc;
};

#define RISCV64_THREAD_STATE_COUNT \
  (sizeof(struct riscv64_thread_state) / sizeof(natural_t))

struct riscv64_float_state {
  uint64_t f[32];
  uint64_t fcsr;
};

#define RISCV64_FLOAT_STATE_COUNT \
  (sizeof(struct riscv64_float_state) / sizeof(natural_t))

#endif
