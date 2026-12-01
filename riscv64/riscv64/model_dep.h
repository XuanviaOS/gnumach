#ifndef _RISCV64_MODEL_DEP_H_
#define _RISCV64_MODEL_DEP_H_

#include <device/dtb.h>
#include <mach/boolean.h>
#include <mach/vm_prot.h>
#include <sys/types.h>

extern boolean_t riscv_has_double_float;

void machine_init(void);
void c_boot_entry(unsigned long hart, dtb_t dtb);
void riscv_boot_high(void);
void machine_idle(int cpu);
void machine_relax(void);
void startrtclock(void);
void resettodr(void);
void halt_cpu(void) __attribute__((noreturn));
void halt_all_cpus(boolean_t reboot) __attribute__((noreturn));
vm_offset_t timemmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
vm_offset_t memmmap(dev_t dev, vm_offset_t off, vm_prot_t prot);
void riscv_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri);
#if NCPUS > 1
unsigned long riscv_kernel_satp(void);
void riscv_ast_interrupt(void);
void riscv_remote_tlb_flush(vm_offset_t address, vm_size_t size);
#endif

#endif
