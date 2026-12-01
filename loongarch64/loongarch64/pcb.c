#include <string.h>
#include <kern/counters.h>
#include <kern/slab.h>
#include <loongarch64/locore.h>
#include <loongarch64/model_dep.h>
#include <loongarch64/pcb.h>
#include <loongarch64/percpu.h>
#include <loongarch64/proc_reg.h>
#include <loongarch64/spl.h>
#include <vm/vm_map.h>
#include <vm/pmap.h>

static struct kmem_cache pcb_cache;

extern thread_t loongarch_switch_context(struct loongarch64_kernel_state *,
                                    struct loongarch64_kernel_state *, thread_t);

void
loongarch_fpu_acquire(thread_t thread)
{
  spl_t spl = splsched();
  thread_t owner = percpu_get(thread_t, fpu_owner);

  csr_change(CSR_EUEN, EUEN_FPE, EUEN_FPE);
  if (thread != owner) {
    if (owner != THREAD_NULL)
      loongarch_fpu_save(&owner->pcb->fp);
    loongarch_fpu_load(&thread->pcb->fp);
    percpu_assign(fpu_owner, thread);
  }
  splx(spl);
}

static void
loongarch_fpu_invalidate(thread_t thread)
{
  spl_t spl = splsched();

  if (percpu_get(thread_t, fpu_owner) == thread) {
    percpu_assign(fpu_owner, THREAD_NULL);
    csr_change(CSR_EUEN, EUEN_FPE, 0);
  }
  splx(spl);
}

void
pcb_module_init(void)
{
  kmem_cache_init(&pcb_cache, "pcb", sizeof(struct pcb),
                  alignof(struct pcb), NULL, 0);
}

void
pcb_init(task_t task, thread_t thread)
{
  thread->pcb = NULL;
  if (task == kernel_task)
    return;

  thread->pcb = (pcb_t)kmem_cache_alloc(&pcb_cache);
  if (thread->pcb == NULL)
    panic("pcb_init: no memory");
  memset(thread->pcb, 0, sizeof(*thread->pcb));
  counter(if (++c_threads_current > c_threads_max)
    c_threads_max = c_threads_current);
}

void
pcb_terminate(thread_t thread)
{
  if (thread->pcb == NULL)
    return;

  loongarch_fpu_invalidate(thread);
  counter(if (--c_threads_current < c_threads_min)
    c_threads_min = c_threads_current);
  kmem_cache_free(&pcb_cache, (vm_offset_t) thread->pcb);
  thread->pcb = NULL;
}

void
pcb_collect(thread_t thread)
{
}

void
stack_attach(thread_t thread, vm_offset_t stack, void (*continuation)(thread_t))
{
  struct loongarch64_kernel_state *context = STACK_CONTEXT(stack);

  assert(thread->kernel_stack == 0);
  thread->kernel_stack = stack;
  memset(context, 0, sizeof(*context));
  context->ra = (vm_offset_t) Thread_continue;
  context->sp = (vm_offset_t) context;
  context->saved[0] = (vm_offset_t) continuation;
  counter(if (++c_stacks_current > c_stacks_max)
    c_stacks_max = c_stacks_current);
}

vm_offset_t
stack_detach(thread_t thread)
{
  vm_offset_t stack = thread->kernel_stack;

  thread->kernel_stack = 0;
  counter(if (--c_stacks_current < c_stacks_min)
    c_stacks_min = c_stacks_current);
  return stack;
}

static void
activate_thread(thread_t old, thread_t new)
{
  if (old == THREAD_NULL || old->task != new->task)
    pmap_activate(vm_map_pmap(new->task->map), new, cpu_number());
  if (loongarch_has_double_float) {
    thread_t owner = percpu_get(thread_t, fpu_owner);

#if NCPUS > 1
    if (owner == old && old != THREAD_NULL && old != new) {
      csr_change(CSR_EUEN, EUEN_FPE, EUEN_FPE);
      loongarch_fpu_save(&old->pcb->fp);
      percpu_assign(fpu_owner, THREAD_NULL);
      owner = THREAD_NULL;
    }
#endif
    csr_change(CSR_EUEN, EUEN_FPE, new == owner ? EUEN_FPE : 0);
  }
  percpu_assign(active_thread, new);
  percpu_assign(active_stack, new->kernel_stack);
}

void
stack_handoff(thread_t old, thread_t new)
{
  assert(new->kernel_stack == 0);
  new->kernel_stack = old->kernel_stack;
  old->kernel_stack = 0;
  activate_thread(old, new);
}

thread_t
switch_context(thread_t old, continuation_t continuation, thread_t new)
{
  struct loongarch64_kernel_state *save = NULL;

  if (continuation == NULL)
    save = STACK_CONTEXT(old->kernel_stack);
  old->swap_func = continuation;
  activate_thread(old, new);
  return loongarch_switch_context(save, STACK_CONTEXT(new->kernel_stack), old);
}

void
load_context(thread_t thread)
{
  activate_thread(THREAD_NULL, thread);
  loongarch_switch_context(NULL, STACK_CONTEXT(thread->kernel_stack), THREAD_NULL);
  __builtin_unreachable();
}

void
thread_set_syscall_return(thread_t thread, kern_return_t result)
{
  USER_REGS(thread)->x[4] = result;
}

kern_return_t
thread_getstatus(thread_t thread, int flavor, thread_state_t state,
                 unsigned int *count)
{
  if (flavor == THREAD_STATE_FLAVOR_LIST) {
    unsigned int required = loongarch_has_double_float ? 2 : 1;

    if (*count < required)
      return KERN_INVALID_ARGUMENT;
    state[0] = LOONGARCH64_THREAD_STATE;
    if (loongarch_has_double_float)
      state[1] = LOONGARCH64_FLOAT_STATE;
    *count = required;
    return KERN_SUCCESS;
  }
  if (thread->pcb == NULL)
    return KERN_INVALID_ARGUMENT;

  switch (flavor) {
  case LOONGARCH64_THREAD_STATE:
    if (*count < LOONGARCH64_THREAD_STATE_COUNT)
      return KERN_INVALID_ARGUMENT;
    memcpy(state, USER_REGS(thread), sizeof(*USER_REGS(thread)));
    *count = LOONGARCH64_THREAD_STATE_COUNT;
    return KERN_SUCCESS;
  case LOONGARCH64_FLOAT_STATE: {
    spl_t spl;

    if (!loongarch_has_double_float || *count < LOONGARCH64_FLOAT_STATE_COUNT)
      return KERN_INVALID_ARGUMENT;
    spl = splsched();
    if (percpu_get(thread_t, fpu_owner) == thread) {
      unsigned long euen = csr_change(CSR_EUEN, EUEN_FPE, EUEN_FPE);

      loongarch_fpu_save(&thread->pcb->fp);
      csr_change(CSR_EUEN, EUEN_FPE, euen);
    }
    splx(spl);
    memcpy(state, &thread->pcb->fp, sizeof(thread->pcb->fp));
    *count = LOONGARCH64_FLOAT_STATE_COUNT;
    return KERN_SUCCESS;
  }
  default:
    return KERN_INVALID_ARGUMENT;
  }
}

kern_return_t
thread_setstatus(thread_t thread, int flavor, thread_state_t state,
                 unsigned int count)
{
  if (thread->pcb == NULL)
    return KERN_INVALID_ARGUMENT;

  switch (flavor) {
  case LOONGARCH64_THREAD_STATE: {
    struct loongarch64_thread_state user;

    if (count < LOONGARCH64_THREAD_STATE_COUNT)
      return KERN_INVALID_ARGUMENT;
    memcpy(&user, state, sizeof(user));
    if (user.pc >= VM_MAX_USER_ADDRESS || (user.pc & 3) != 0 ||
        user.x[3] > VM_MAX_USER_ADDRESS)
      return KERN_INVALID_ARGUMENT;
    user.x[0] = 0;
    *USER_REGS(thread) = user;
    return KERN_SUCCESS;
  }
  case LOONGARCH64_FLOAT_STATE: {
    struct loongarch64_float_state fp;

    if (!loongarch_has_double_float || count < LOONGARCH64_FLOAT_STATE_COUNT)
      return KERN_INVALID_ARGUMENT;
    memcpy(&fp, state, sizeof(fp));
    if ((fp.fcsr & ~FCSR_WRITABLE) != 0 || (fp.fcc & ~0xffUL) != 0)
      return KERN_INVALID_ARGUMENT;
    loongarch_fpu_invalidate(thread);
    thread->pcb->fp = fp;
    return KERN_SUCCESS;
  }
  default:
    return KERN_INVALID_ARGUMENT;
  }
}

vm_offset_t
user_stack_low(vm_size_t size)
{
  return VM_MAX_USER_ADDRESS - size;
}

vm_offset_t
set_user_regs(vm_offset_t base, vm_offset_t size, const struct exec_info *exec,
              vm_size_t args)
{
  vm_offset_t stack = (base + size - args) & -USER_STACK_ALIGN;
  struct loongarch64_thread_state *user = USER_REGS(current_thread());

  user->pc = exec->entry;
  user->x[3] = stack;
  return stack;
}
