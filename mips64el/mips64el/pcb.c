#include <string.h>
#include <kern/counters.h>
#include <kern/slab.h>
#include <mips64el/model_dep.h>
#include <mips64el/pcb.h>
#include <mips64el/percpu.h>
#include <mips64el/proc_reg.h>
#include <vm/vm_map.h>
#include <vm/pmap.h>

static struct kmem_cache pcb_cache;

extern thread_t mips_switch_context(struct mips64el_kernel_state *,
                                    struct mips64el_kernel_state *, thread_t);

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
  struct mips64el_kernel_state *context = STACK_CONTEXT(stack);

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
  struct mips64el_kernel_state *save = NULL;

  if (continuation == NULL)
    save = STACK_CONTEXT(old->kernel_stack);
  old->swap_func = continuation;
  activate_thread(old, new);
  return mips_switch_context(save, STACK_CONTEXT(new->kernel_stack), old);
}

void
load_context(thread_t thread)
{
  activate_thread(THREAD_NULL, thread);
  mips_switch_context(NULL, STACK_CONTEXT(thread->kernel_stack), THREAD_NULL);
  __builtin_unreachable();
}

void
thread_set_syscall_return(thread_t thread, kern_return_t result)
{
  USER_REGS(thread)->x[2] = result;
}

kern_return_t
thread_getstatus(thread_t thread, int flavor, thread_state_t state,
                 unsigned int *count)
{
  if (flavor == THREAD_STATE_FLAVOR_LIST) {
    unsigned int required = mips_has_fpu ? 2 : 1;

    if (*count < required)
      return KERN_INVALID_ARGUMENT;
    state[0] = MIPS64EL_THREAD_STATE;
    if (mips_has_fpu)
      state[1] = MIPS64EL_FLOAT_STATE;
    *count = required;
    return KERN_SUCCESS;
  }
  if (thread->pcb != NULL && flavor == MIPS64EL_FLOAT_STATE && mips_has_fpu &&
      *count >= MIPS64EL_FLOAT_STATE_COUNT) {
    memcpy(state, &thread->pcb->fp, sizeof(thread->pcb->fp));
    *count = MIPS64EL_FLOAT_STATE_COUNT;
    return KERN_SUCCESS;
  }
  if (thread->pcb == NULL || flavor != MIPS64EL_THREAD_STATE ||
      *count < MIPS64EL_THREAD_STATE_COUNT)
    return KERN_INVALID_ARGUMENT;

  memcpy(state, USER_REGS(thread), sizeof(*USER_REGS(thread)));
  *count = MIPS64EL_THREAD_STATE_COUNT;
  return KERN_SUCCESS;
}

kern_return_t
thread_setstatus(thread_t thread, int flavor, thread_state_t state,
                 unsigned int count)
{
  struct mips64el_thread_state user;

  if (thread->pcb != NULL && flavor == MIPS64EL_FLOAT_STATE && mips_has_fpu &&
      count >= MIPS64EL_FLOAT_STATE_COUNT) {
    struct mips64el_float_state fp;

    memcpy(&fp, state, sizeof(fp));
    if (fp.reserved != 0 || (fp.fcsr & FCSR_RESERVED) != 0 ||
        mips_fcsr_pending(fp.fcsr) != 0)
      return KERN_INVALID_ARGUMENT;
    thread->pcb->fp = fp;
    return KERN_SUCCESS;
  }

  if (thread->pcb == NULL || flavor != MIPS64EL_THREAD_STATE ||
      count < MIPS64EL_THREAD_STATE_COUNT)
    return KERN_INVALID_ARGUMENT;

  memcpy(&user, state, sizeof(user));
  if (user.pc >= VM_MAX_USER_ADDRESS || (user.pc & 3) != 0 ||
      user.x[29] > VM_MAX_USER_ADDRESS)
    return KERN_INVALID_ARGUMENT;

  user.x[0] = 0;
  user.x[26] = 0;
  user.x[27] = 0;
  *USER_REGS(thread) = user;
  return KERN_SUCCESS;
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
  struct mips64el_thread_state *user = USER_REGS(current_thread());

  user->pc = exec->entry;
  user->x[25] = exec->entry;
  user->x[29] = stack;
  return stack;
}
