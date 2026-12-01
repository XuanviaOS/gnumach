#ifndef _MACH_MIPS64EL_SYSCALL_SW_H_
#define _MACH_MIPS64EL_SYSCALL_SW_H_

#include <mach/machine/asm.h>

#define kernel_trap(name, number, count) \
ENTRY(name) \
  .set push; .set noreorder; \
  li $2, number; \
  syscall; \
  jr $31; \
  nop; \
  .set pop; \
END(name)

#endif
