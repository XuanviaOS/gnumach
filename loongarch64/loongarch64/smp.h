#ifndef _LOONGARCH64_SMP_H_
#define _LOONGARCH64_SMP_H_

#define cpu_pause() __asm__ volatile ("nop" ::: "memory")

#endif
