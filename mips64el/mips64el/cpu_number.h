#ifndef _MIPS64EL_CPU_NUMBER_H_
#define _MIPS64EL_CPU_NUMBER_H_

#if NCPUS > 1
#include <mips64el/proc_reg.h>

static inline int cpu_number(void)
{
  return cp0_read_sel(CP0_PRID, CP0_EBASE_SEL) & EBASE_CPUNUM;
}

#define cpu_number_slow() cpu_number()
#endif
#endif
