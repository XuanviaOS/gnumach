#ifndef _LOONGARCH64_MODEL_DEP_H_
#define _LOONGARCH64_MODEL_DEP_H_

#include <mach/boolean.h>
#include <mach/vm_prot.h>
#include <sys/types.h>

extern boolean_t loongarch_has_double_float;

void loongarch_boot(unsigned long efi_boot, phys_addr_t args, phys_addr_t systab);
void loongarch_tlb_refill(void);
void machine_init(void);
void machine_idle(int cpu);
void machine_relax(void);
void startrtclock(void);
void resettodr(void);
void halt_cpu(void) __attribute__((noreturn));
void halt_all_cpus(boolean_t reboot) __attribute__((noreturn));
vm_offset_t timemmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
vm_offset_t memmmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
void loongarch_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri);
#if NCPUS > 1
void loongarch_tlb_init(phys_addr_t root);
void loongarch_pmap_offline(void);
void loongarch_tlb_shootdown(void);
void loongarch_ipi_interrupt(void);
#if NCPUS > 1
void loongarch_secondary_main(unsigned long slot) __attribute__((noreturn));
#endif

#endif

#endif
