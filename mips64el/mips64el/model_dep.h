#ifndef _MIPS64EL_MODEL_DEP_H_
#define _MIPS64EL_MODEL_DEP_H_

#include <mach/boolean.h>
#include <mach/vm_prot.h>
#include <sys/types.h>

extern boolean_t mips_has_userlocal;
extern boolean_t mips_has_fpu;

boolean_t mips_boot(unsigned long argc, vm_offset_t argv, vm_offset_t platform_data,
                    phys_addr_t ram_size);
void machine_init(void);
void machine_idle(int cpu);
void machine_relax(void);
void startrtclock(void);
void resettodr(void);
void halt_cpu(void) __attribute__((noreturn));
void halt_all_cpus(boolean_t reboot) __attribute__((noreturn));
vm_offset_t timemmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
vm_offset_t memmmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
void mips_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri);
void delay(int usec);
#if NCPUS > 1
void mips_secondary_main(unsigned long slot) __attribute__((noreturn));
#endif

#endif
