#ifndef _RISCV64_LOCK_H_
#define _RISCV64_LOCK_H_

#if NCPUS > 1
#error "RISC-V machine locks require SMP support"
#endif

#endif
