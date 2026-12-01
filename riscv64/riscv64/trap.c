#include <kern/ast.h>
#include <kern/exception.h>
#include <kern/syscall_sw.h>
#include <mach/exception.h>
#include <riscv64/locore.h>
#include <riscv64/model_dep.h>
#include <riscv64/pcb.h>
#include <riscv64/percpu.h>
#include <riscv64/pmap.h>
#include <riscv64/proc_reg.h>
#include <riscv64/trap.h>
#include <string.h>
#include <vm/vm_fault.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

extern void riscv_user_return(const struct riscv64_thread_state *, vm_offset_t)
  __attribute__((noreturn));
extern long riscv_invoke_trap(generic_trap_function, const unsigned long *);
extern const char riscv_copy_start[], riscv_copy_end[], riscv_copy_fault[];

void
thread_exception_return(void)
{
  do {
    splsched();
    if (!ast_needed(cpu_number())) {
      thread_t thread = current_thread();

      riscv_fpu_prepare_return(thread);
      riscv_user_return(USER_REGS(thread),
                        (vm_offset_t) STACK_CONTEXT(current_stack()));
    }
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
  USER_REGS(current_thread())->x[10] = result;
  thread_exception_return();
}

static void
syscall(struct riscv64_thread_state *user)
{
  unsigned long index = 0UL - user->x[17];
  unsigned long args[11] = { 0 };
  const mach_trap_t *trap;

  if (index == 0 || index >= mach_trap_count)
    exception(EXC_SOFTWARE, EXC_RISCV64_ECALL_U, user->x[17]);

  trap = &mach_trap_table[index];
  assert(trap->mach_trap_arg_count <= sizeof(args) / sizeof(args[0]));
  memcpy(args, &user->x[10], 7 * sizeof(args[0]));
  args[7] = user->x[5];

  user->pc += 4;
  if (trap->mach_trap_arg_count > 8 &&
      copyin((const void *)user->x[2], &args[8],
             (trap->mach_trap_arg_count - 8) * sizeof(args[0])))
    exception(EXC_BAD_ACCESS, KERN_INVALID_ADDRESS, user->x[2]);

  user->x[10] = riscv_invoke_trap(trap->mach_trap_function, args);
}

static vm_prot_t
fault_protection(unsigned long cause)
{
  switch (cause) {
  case 12:
    return VM_PROT_EXECUTE;
  case 13:
    return VM_PROT_READ;
  case 15:
    return VM_PROT_WRITE;
  default:
    return VM_PROT_NONE;
  }
}

void
riscv_trap(struct riscv64_trap_frame *frame, unsigned long cause,
           vm_offset_t address)
{
  boolean_t user = !(frame->status & SSTATUS_SPP);
  vm_prot_t prot;
  kern_return_t result;

  if (user) {
    thread_t thread = current_thread();

    if (riscv_has_double_float) {
      if ((frame->status & SSTATUS_FS_MASK) == SSTATUS_FS_DIRTY)
        riscv_fpu_save(&thread->pcb->fp);
      sstatus_write(sstatus_read() & ~SSTATUS_FS_MASK);
    }
    *USER_REGS(thread) = frame->user;
  }

  if (cause >> 63) {
    if (cause == ((1UL << 63) | 5))
      riscv_timer_interrupt(user, frame->user.pc,
                            (frame->status & SSTATUS_SPIE) != 0);
#if NCPUS > 1
    else if (cause == ((1UL << 63) | 1))
      riscv_ast_interrupt();
#endif
    else
      panic("Unexpected RISC-V interrupt %#lx", cause);
    if (user)
      thread_exception_return();
    return;
  }

  prot = fault_protection(cause);
  if (!user) {
    if (prot != VM_PROT_NONE && (frame->status & SSTATUS_SPIE) &&
        address >= kernel_virtual_start && address < kernel_virtual_end) {
      spl0();
      result = vm_fault(kernel_map, trunc_page(address), prot,
                        FALSE, FALSE, NULL);
      splsched();
      if (result == KERN_SUCCESS)
        return;
    }
    if ((frame->status & SSTATUS_SUM) &&
        frame->user.pc >= (vm_offset_t)riscv_copy_start &&
        frame->user.pc < (vm_offset_t)riscv_copy_end &&
        address < VM_MAX_USER_ADDRESS) {
      if (prot != VM_PROT_NONE) {
        spl0();
        result = vm_fault(current_map(), trunc_page(address), prot,
                          FALSE, FALSE, NULL);
        splsched();
        if (result == KERN_SUCCESS)
          return;
      }
      frame->status &= ~SSTATUS_SUM;
      frame->user.pc = (vm_offset_t)riscv_copy_fault;
      return;
    }
    panic("RISC-V supervisor trap %#lx at %#lx accessing %#lx", cause,
          (vm_offset_t)frame->user.pc, address);
  }

  spl0();
  if (prot != VM_PROT_NONE) {
    result = KERN_INVALID_ADDRESS;
    if (address < VM_MAX_USER_ADDRESS)
      result = vm_fault(current_map(), trunc_page(address), prot,
                        FALSE, FALSE, NULL);
    if (result == KERN_SUCCESS)
      thread_exception_return();
    exception(EXC_BAD_ACCESS, result, address);
  }

  switch (cause) {
  case EXC_RISCV64_ECALL_U:
    syscall(USER_REGS(current_thread()));
    thread_exception_return();
  case EXC_RISCV64_ILLEGAL_INSTR:
    exception(EXC_BAD_INSTRUCTION, cause, address);
  case EXC_RISCV64_BREAKPOINT:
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
