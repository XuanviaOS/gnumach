#ifndef _LOONGARCH64_SMP_H_
#define _LOONGARCH64_SMP_H_

#if NCPUS > 1
void loongarch_poll_tlb(void);
#define cpu_pause() loongarch_poll_tlb()
#else
#define cpu_pause() __asm__ volatile ("nop" ::: "memory")
#endif

#endif
