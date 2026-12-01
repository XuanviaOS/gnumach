#ifndef _MACH_LOONGARCH64_THREAD_STATUS_H_
#define _MACH_LOONGARCH64_THREAD_STATUS_H_

#include <mach/machine/vm_types.h>

#define LOONGARCH64_THREAD_STATE 1
#define LOONGARCH64_FLOAT_STATE 2

struct loongarch64_thread_state {
  uint64_t x[32];
  uint64_t pc;
};

#define LOONGARCH64_THREAD_STATE_COUNT \
  (sizeof(struct loongarch64_thread_state) / sizeof(natural_t))

struct loongarch64_float_state {
  uint64_t f[32];
  uint64_t fcc;
  uint64_t fcsr;
};

#define LOONGARCH64_FLOAT_STATE_COUNT \
  (sizeof(struct loongarch64_float_state) / sizeof(natural_t))

#endif
