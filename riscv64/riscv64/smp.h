#ifndef _RISCV64_SMP_H_
#define _RISCV64_SMP_H_

#define cpu_pause() __asm__ volatile ("nop" ::: "memory")

#endif
