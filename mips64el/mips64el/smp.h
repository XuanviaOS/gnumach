#ifndef _MIPS64EL_SMP_H_
#define _MIPS64EL_SMP_H_

#if NCPUS > 1
void mips_poll_tlb(void);
#endif

static inline void cpu_pause(void)
{
#if NCPUS > 1
  mips_poll_tlb();
#endif
  asm volatile ("nop" ::: "memory");
}

#endif
