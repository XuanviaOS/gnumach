#include <string.h>
#include <kern/ast.h>
#include <kern/exception.h>
#include <kern/syscall_sw.h>
#include <mach/exception.h>
#include <mips64el/locore.h>
#include <mips64el/model_dep.h>
#include <mips64el/percpu.h>
#include <mips64el/pmap.h>
#include <mips64el/spl.h>
#include <mips64el/trap.h>
#include <vm/pmap.h>
#include <vm/vm_fault.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

extern void mips_user_return(const struct mips64el_thread_state *, vm_offset_t,
                             unsigned long)
  __attribute__((noreturn));
extern long mips_invoke_trap(generic_trap_function, const unsigned long *);
extern const char mips_copy_start[], mips_copy_end[], mips_copy_fault[];

void
thread_exception_return(void)
{
  do {
    splsched();
    if (!ast_needed(cpu_number())) {
      pcb_t pcb = current_thread()->pcb;
      unsigned long fp_status = mips_has_fpu ? STATUS_CU1 | STATUS_FR : 0;

      if (mips_has_userlocal)
        cp0_write_sel(CP0_CONTEXT, CP0_USERLOCAL_SEL, pcb->user.userlocal);
      if (fp_status) {
        cp0_write(CP0_STATUS, cp0_read(CP0_STATUS) | fp_status);
        mips_fpu_load(&pcb->fp);
      }
      mips_user_return(&pcb->user, (vm_offset_t)STACK_CONTEXT(current_stack()),
                       fp_status);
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
  USER_REGS(current_thread())->x[2] = result;
  thread_exception_return();
}

static void
mips_syscall(struct mips64el_thread_state *user, unsigned long cause)
{
  unsigned long index = 0UL - user->x[2];
  unsigned long args[11] = { 0 };
  const mach_trap_t *trap;

  if ((cause & CAUSE_BD) || index == 0 || index >= mach_trap_count)
    exception(EXC_SOFTWARE, EXC_MIPS64EL_SYSCALL, user->x[2]);
  trap = &mach_trap_table[index];
  assert(trap->mach_trap_arg_count <= ARRAY_SIZE(args));
  memcpy(args, &user->x[4], 8 * sizeof(args[0]));
  user->pc += 4;
  if (trap->mach_trap_arg_count > 8 &&
      copyin((const void *)user->x[29], &args[8],
             (trap->mach_trap_arg_count - 8) * sizeof(args[0])))
    exception(EXC_BAD_ACCESS, KERN_INVALID_ADDRESS, user->x[29]);
  user->x[2] = mips_invoke_trap(trap->mach_trap_function, args);
}

static vm_prot_t
fault_protection(unsigned int code, boolean_t fetch)
{
  switch (code) {
  case 1:
  case 3:
    return VM_PROT_WRITE;
  case 2:
    return fetch ? VM_PROT_EXECUTE : VM_PROT_READ;
  case 19:
    return VM_PROT_READ;
  case 20:
    return VM_PROT_EXECUTE;
  default:
    return VM_PROT_NONE;
  }
}

static boolean_t
mips_emulate_userlocal(struct mips64el_thread_state *user, unsigned long cause)
{
  uint32_t instruction;
  unsigned int target;

  if (mips_has_userlocal || (cause & CAUSE_BD) ||
      copyin((const void *)user->pc, &instruction, sizeof(instruction)) ||
      (instruction & 0xffe0ffffU) != 0x7c00e83bU)
    return FALSE;

  target = (instruction >> 16) & 31;
  if (target != 0)
    user->x[target] = user->userlocal;
  user->pc += 4;
  return TRUE;
}

void
mips_trap(struct mips64el_trap_frame *frame, unsigned long cause,
          vm_offset_t address)
{
  boolean_t user = (frame->status & STATUS_KSU_MASK) == STATUS_USER;
  vm_offset_t pc = frame->user.pc;
  unsigned int code = CAUSE_EXCCODE(cause);
  kern_return_t result;
  vm_prot_t prot;

  if (user) {
    pcb_t pcb = current_thread()->pcb;

    frame->user.userlocal = pcb->user.userlocal;
    pcb->user = frame->user;
    if (mips_has_fpu) {
      mips_fpu_save(&pcb->fp);
      pcb->fp.fcsr &= ~mips_fcsr_pending(pcb->fp.fcsr);
      cp0_write(CP0_STATUS, cp0_read(CP0_STATUS) & ~STATUS_CU1);
    }
  }

  if (code == 0) {
    if (!(cause & CAUSE_TI))
      panic("Unexpected Malta interrupt %#lx", cause);
    mips_timer_interrupt(user, pc, (frame->status & STATUS_IE) != 0);
    if (user)
      thread_exception_return();
    return;
  }

  prot = fault_protection(code, address == pc + ((cause & CAUSE_BD) ? 4 : 0));
  if (!user) {
    if (prot != VM_PROT_NONE && address >= kernel_virtual_start &&
        address < kernel_virtual_end) {
      if (pmap_fault_fixup(kernel_pmap, address, prot))
        return;
      if (frame->status & STATUS_IE) {
        spl0();
        result = vm_fault(kernel_map, trunc_page(address), prot,
                          FALSE, FALSE, NULL);
        splsched();
        if (result == KERN_SUCCESS)
          return;
      }
    }
    if (pc >= (vm_offset_t)mips_copy_start && pc < (vm_offset_t)mips_copy_end &&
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
      frame->user.pc = (vm_offset_t)mips_copy_fault;
      return;
    }
    panic("MIPS64EL kernel trap %u at %#lx accessing %#lx", code, pc, address);
  }

  if (prot != VM_PROT_NONE) {
    result = KERN_INVALID_ADDRESS;
    if (address < VM_MAX_USER_ADDRESS) {
      if (pmap_fault_fixup(vm_map_pmap(current_map()), address, prot))
        thread_exception_return();
      spl0();
      result = vm_fault(current_map(), trunc_page(address), prot,
                        FALSE, FALSE, NULL);
    }
    if (result == KERN_SUCCESS)
      thread_exception_return();
    spl0();
    exception(EXC_BAD_ACCESS, result, address);
  }

  spl0();
  switch (code) {
  case EXC_MIPS64EL_SYSCALL:
    mips_syscall(USER_REGS(current_thread()), cause);
    thread_exception_return();
  case EXC_MIPS64EL_RESERVED_INSTRUCTION:
    if (mips_emulate_userlocal(USER_REGS(current_thread()), cause))
      thread_exception_return();
    exception(EXC_BAD_INSTRUCTION, code, pc);
  case EXC_MIPS64EL_COPROCESSOR_UNUSABLE:
    exception(EXC_BAD_INSTRUCTION, code, pc);
  case EXC_MIPS64EL_OVERFLOW:
  case EXC_MIPS64EL_FLOATING_POINT:
    exception(EXC_ARITHMETIC, code, pc);
  case EXC_MIPS64EL_BREAK:
  case EXC_MIPS64EL_TRAP:
    exception(EXC_BREAKPOINT, code, pc);
  default:
    exception(EXC_BAD_ACCESS, code, address);
  }
}

vm_offset_t
interrupted_pc(thread_t thread)
{
  return thread->pcb != NULL ? USER_REGS(thread)->pc : 0;
}
