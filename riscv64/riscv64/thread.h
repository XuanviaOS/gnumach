#ifndef _RISCV64_THREAD_H_
#define _RISCV64_THREAD_H_

#include <mach/machine/thread_status.h>
#include <riscv64/vm_param.h>

typedef struct pcb {
  struct riscv64_thread_state user;
  struct riscv64_float_state fp;
} *pcb_t;

struct riscv64_kernel_state {
  unsigned long ra;
  unsigned long sp;
  unsigned long saved[12];
};

struct riscv64_trap_frame {
  struct riscv64_thread_state user;
  unsigned long status;
} __attribute__((aligned(16)));

#define USER_REGS(thread) (&(thread)->pcb->user)
#define KERNEL_STACK_ALIGN 16
#define USER_STACK_ALIGN 16
#define STACK_CONTEXT(stack) ((struct riscv64_kernel_state *) \
  ((stack) + KERNEL_STACK_SIZE) - 1)

#endif
