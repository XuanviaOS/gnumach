#ifndef _LOONGARCH64_LOCK_H_
#define _LOONGARCH64_LOCK_H_

#if NCPUS > 1
#error "LoongArch machine locks require SMP support"
#endif

#endif
