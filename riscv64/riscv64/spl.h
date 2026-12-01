#ifndef _RISCV64_SPL_H_
#define _RISCV64_SPL_H_

typedef int spl_t;

#define SPL0 0
#define SPL7 7

static inline void spl0(void)
{
  __asm__ volatile ("csrsi sstatus, 2" ::: "memory");
}

static inline spl_t spl7(void)
{
  unsigned long status;

  __asm__ volatile ("csrrci %0, sstatus, 2" : "=r" (status) :: "memory");
  return (status & 2) ? SPL0 : SPL7;
}

static inline void splx(spl_t spl)
{
  if (spl == SPL0)
    spl0();
}

#define splhigh spl7
#define splsoftclock spl7
#define splnet spl7
#define splhdw spl7
#define splbio spl7
#define spldcm spl7
#define spltty spl7
#define splimp spl7
#define splvm spl7
#define splclock spl7
#define splsched spl7
#define assert_splsched() assert(splsched() == SPL7)

extern int spl_init;

static inline void setsoftclock(void)
{
  __builtin_unreachable();
}

#endif
