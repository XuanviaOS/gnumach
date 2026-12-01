#include <kern/ast.h>
#include <kern/exception.h>
#include <kern/syscall_sw.h>
#include <mach/exception.h>
#include <loongarch64/locore.h>
#include <loongarch64/model_dep.h>
#include <loongarch64/pcb.h>
#include <loongarch64/percpu.h>
#include <loongarch64/proc_reg.h>
#include <loongarch64/trap.h>
#include <string.h>
#include <vm/pmap.h>
#include <vm/vm_fault.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

extern void loongarch_user_return(const struct loongarch64_thread_state *, vm_offset_t)
  __attribute__((noreturn));
extern long loongarch_invoke_trap(generic_trap_function, const unsigned long *);
extern const char loongarch_copy_start[], loongarch_copy_end[], loongarch_copy_fault[];

void
thread_exception_return(void)
{
  do {
    splsched();
    if (!ast_needed(cpu_number()))
      loongarch_user_return(USER_REGS(current_thread()),
                        (vm_offset_t) STACK_CONTEXT(current_stack()));
    ast_taken();
  } while (TRUE);
}

void
thread_bootstrap_return(void)
{
  thread_exception_return();
}

void
thread_syscall_return(kern_return_t result)
{
  USER_REGS(current_thread())->x[4] = result;
  thread_exception_return();
}

static void
syscall(struct loongarch64_thread_state *user)
{
  unsigned long index = 0UL - user->x[12];
  unsigned long args[11] = { 0 };
  const mach_trap_t *trap;

  if (index == 0 || index >= mach_trap_count)
    exception(EXC_SOFTWARE, EXC_LOONGARCH64_SYS, user->x[12]);

  trap = &mach_trap_table[index];
  assert(trap->mach_trap_arg_count <= sizeof(args) / sizeof(args[0]));
  memcpy(args, &user->x[4], 8 * sizeof(args[0]));

  user->pc += 4;
  if (trap->mach_trap_arg_count > 8 &&
      copyin((const void *)user->x[3], &args[8],
             (trap->mach_trap_arg_count - 8) * sizeof(args[0])))
    exception(EXC_BAD_ACCESS, KERN_INVALID_ADDRESS, user->x[3]);

  user->x[4] = loongarch_invoke_trap(trap->mach_trap_function, args);
}

static vm_prot_t
fault_protection(unsigned long cause)
{
  switch (cause) {
  case 3:
  case 6:
    return VM_PROT_EXECUTE;
  case 1:
  case 5:
    return VM_PROT_READ;
  case 2:
  case 4:
    return VM_PROT_WRITE;
  default:
    return VM_PROT_NONE;
  }
}

void
loongarch_trap(struct loongarch64_trap_frame *frame, unsigned long estat,
           vm_offset_t address)
{
  boolean_t user = (frame->status & PRMD_PPLV) != 0;
  unsigned int cause = estat >> 16 & 0x3f;
  vm_prot_t prot;
  kern_return_t result;

  if (user)
    *USER_REGS(current_thread()) = frame->user;

  if (cause == 0) {
    unsigned long pending = estat & csr_read(CSR_ECFG);

#if NCPUS > 1
    if (pending & LOONGARCH_IPI_IRQ)
      loongarch_ipi_interrupt();
#endif
    if (!(pending & (LOONGARCH_TIMER_IRQ | LOONGARCH_IPI_IRQ)))
      panic("Unexpected LoongArch interrupt %#lx", estat);
    if (pending & LOONGARCH_TIMER_IRQ)
      loongarch_timer_interrupt(user, frame->user.pc,
                                (frame->status & PRMD_PIE) != 0);
    if (user)
      thread_exception_return();
    return;
  }

  prot = fault_protection(cause);
  if (!user) {
    if (address >= kernel_virtual_start && address < kernel_virtual_end &&
        prot != VM_PROT_NONE) {
      if (pmap_fault_fixup(kernel_pmap, address, prot))
        return;
      spl0();
      result = vm_fault(kernel_map, trunc_page(address), prot,
                        FALSE, FALSE, NULL);
      splsched();
      if (result == KERN_SUCCESS)
        return;
    }
    if (frame->user.pc >= (vm_offset_t)loongarch_copy_start &&
        frame->user.pc < (vm_offset_t)loongarch_copy_end &&
        address < VM_MAX_USER_ADDRESS) {
      if (prot != VM_PROT_NONE) {
        if (pmap_fault_fixup(vm_map_pmap(current_map()), address, prot))
          return;
        spl0();
        result = vm_fault(current_map(), trunc_page(address), prot,
                          FALSE, FALSE, NULL);
        splsched();
        if (result == KERN_SUCCESS)
          return;
      }
      frame->user.pc = (vm_offset_t)loongarch_copy_fault;
      return;
    }
    panic("LoongArch kernel trap %#x at %#lx accessing %#lx", cause,
          (vm_offset_t)frame->user.pc, address);
  }

  spl0();
  if (prot != VM_PROT_NONE) {
    result = KERN_INVALID_ADDRESS;
    if (address < VM_MAX_USER_ADDRESS) {
      if (pmap_fault_fixup(vm_map_pmap(current_map()), address, prot))
        thread_exception_return();
      result = vm_fault(current_map(), trunc_page(address), prot,
                        FALSE, FALSE, NULL);
    }
    if (result == KERN_SUCCESS)
      thread_exception_return();
    exception(EXC_BAD_ACCESS, result, address);
  }

  switch (cause) {
  case EXC_LOONGARCH64_SYS:
    syscall(USER_REGS(current_thread()));
    thread_exception_return();
  case EXC_LOONGARCH64_FPD:
    if (loongarch_has_double_float) {
      loongarch_fpu_acquire(current_thread());
      thread_exception_return();
    }
    exception(EXC_BAD_INSTRUCTION, cause, frame->user.pc);
  case EXC_LOONGARCH64_FPE:
    exception(EXC_ARITHMETIC, cause, frame->user.pc);
  case EXC_LOONGARCH64_INE:
  case EXC_LOONGARCH64_IPE:
    exception(EXC_BAD_INSTRUCTION, cause, address);
  case EXC_LOONGARCH64_BRK:
    exception(EXC_BREAKPOINT, cause, frame->user.pc);
  default:
    exception(EXC_BAD_ACCESS, cause, address);
  }
}

vm_offset_t
interrupted_pc(thread_t thread)
{
  return thread->pcb != NULL ? USER_REGS(thread)->pc : 0;
}
