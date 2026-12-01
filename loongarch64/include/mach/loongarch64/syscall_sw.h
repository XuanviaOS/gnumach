#ifndef _MACH_LOONGARCH64_SYSCALL_SW_H_
#define _MACH_LOONGARCH64_SYSCALL_SW_H_

#include <mach/machine/asm.h>

#define kernel_trap(name, number, count) \
ENTRY(name) \
  li.d $t0, number; \
  syscall 0; \
  jr $ra; \
END(name)

#endif
