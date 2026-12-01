#ifndef _MIPS64EL_THREAD_H_
#define _MIPS64EL_THREAD_H_

#include <mach/machine/thread_status.h>
#include <mips64el/vm_param.h>

typedef struct pcb {
  struct mips64el_thread_state user;
  struct mips64el_float_state fp;
} *pcb_t;

struct mips64el_kernel_state {
  unsigned long ra;
  unsigned long sp;
  unsigned long saved[10];
};

struct mips64el_trap_frame {
  struct mips64el_thread_state user;
  unsigned long status;
} __attribute__((aligned(16)));

#define USER_REGS(thread) (&(thread)->pcb->user)
#define KERNEL_STACK_ALIGN 16
#define USER_STACK_ALIGN 16
#define STACK_CONTEXT(stack) ((struct mips64el_kernel_state *) \
  ((stack) + KERNEL_STACK_SIZE) - 1)

#endif
