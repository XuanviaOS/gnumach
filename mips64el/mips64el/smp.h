#ifndef _MIPS64EL_SMP_H_
#define _MIPS64EL_SMP_H_

#define cpu_pause() __asm__ volatile ("nop" ::: "memory")

#endif
