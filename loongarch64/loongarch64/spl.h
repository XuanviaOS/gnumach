#ifndef _LOONGARCH64_SPL_H_
#define _LOONGARCH64_SPL_H_

#include <loongarch64/proc_reg.h>

typedef int spl_t;

#define SPL0 0
#define SPL7 7

static inline void spl0(void)
{
  csr_change(CSR_CRMD, CRMD_IE, CRMD_IE);
}

static inline spl_t spl7(void)
{
  return csr_change(CSR_CRMD, CRMD_IE, 0) & CRMD_IE ? SPL0 : SPL7;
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
#define assert_splsched() assert(!(csr_read(CSR_CRMD) & CRMD_IE))

extern int spl_init;

static inline void setsoftclock(void)
{
  __builtin_unreachable();
}

#endif
