#include <testlib.h>

#include <mach/host_info.h>
#include <mach/processor_info.h>
#include <mach.user.h>
#include <mach_host.user.h>

enum { max_cpus = 16, iterations = 64 };

static unsigned int entered, finished, start, total;
static unsigned int observed, online;
static unsigned int old_mapping_seen, new_mapping_ready;
static vm_address_t shared_address;
static boolean_t default_pset;

static void
sample_worker_cpu(thread_t self, unsigned long slot)
{
  thread_sched_info_data_t info;
  mach_msg_type_number_t count = THREAD_SCHED_INFO_COUNT;

  ASSERT_RET(thread_info(self, THREAD_SCHED_INFO, (thread_info_t) &info,
                         &count), "read worker CPU from scheduler");
  ASSERT(info.last_processor >= 0 && info.last_processor < online,
         "unexpected worker CPU");
  ASSERT(default_pset || info.last_processor == slot,
         "worker left its dedicated CPU");
  __atomic_fetch_or(&observed, 1U << info.last_processor, __ATOMIC_RELAXED);
}

static void
worker(void *arg)
{
  unsigned long slot = (uintptr_t) arg;
  unsigned int mask = 1U << slot;
  thread_t self = mach_thread_self();
#ifdef __riscv
  const uint64_t half = UINT64_C(0x3fe0000000000000);

  asm volatile(".option push; .option arch, +d; fcvt.d.l fs11, %0; .option pop"
               :: "r"(slot));
#elif defined(__loongarch__)
  const uint64_t half = UINT64_C(0x3fe0000000000000);

  asm volatile("movgr2fr.d $fs7, %0; ffint.d.l $fs7, $fs7" :: "r"(slot));
#elif defined(__mips__)
  const uint64_t half = UINT64_C(0x3fe0000000000000);

  asm volatile(".set push; .set hardfloat; dmtc1 %0, $f24; "
               "cvt.d.l $f24, $f24; .set pop" :: "r"(slot));
#else
  volatile double value = slot;
#endif

#ifdef __aarch64__
  unsigned long current_slot;

  asm volatile("mrs %0, TPIDRRO_EL0" : "=r"(current_slot));
  if (!default_pset)
    ASSERT(current_slot == slot, "thread is not on its assigned CPU");
#endif
  ASSERT((__atomic_fetch_or(&entered, mask, __ATOMIC_ACQ_REL) & mask) == 0,
         "duplicate worker slot");
  while (!__atomic_load_n(&start, __ATOMIC_ACQUIRE))
    __atomic_signal_fence(__ATOMIC_ACQUIRE);

  volatile unsigned int *shared_word = (void *) shared_address;
  ASSERT(*shared_word == 1, "worker did not see the original mapping");
  __atomic_fetch_or(&old_mapping_seen, mask, __ATOMIC_RELEASE);
  while (!__atomic_load_n(&new_mapping_ready, __ATOMIC_ACQUIRE))
    __atomic_signal_fence(__ATOMIC_ACQUIRE);
  ASSERT(*shared_word == 2, "worker retained a stale mapping after remap");

  for (unsigned int iteration = 0; iteration < iterations; iteration++)
    {
      vm_address_t address = 0;
      ASSERT_RET(vm_allocate(mach_task_self(), &address, vm_page_size, TRUE),
                 "allocate and fault in a page from the worker");
      volatile unsigned int *word = (void *) address;
      *word = mask + iteration;
#ifdef __riscv
      asm volatile(".option push; .option arch, +d; fmv.d.x ft0, %0; "
                   "fadd.d fs11, fs11, ft0; .option pop" :: "r"(half));
#elif defined(__loongarch__)
      asm volatile("movgr2fr.d $ft0, %0; fadd.d $fs7, $fs7, $ft0" :: "r"(half));
#elif defined(__mips__)
      asm volatile(".set push; .set hardfloat; dmtc1 %0, $f0; "
                   "add.d $f24, $f24, $f0; .set pop" :: "r"(half));
#else
      value += 0.5;
#endif
      ASSERT(*word == mask + iteration, "worker VM page corrupted");
      ASSERT_RET(vm_deallocate(mach_task_self(), address, vm_page_size),
                 "deallocate the worker page");
      __atomic_fetch_add(&total, 1, __ATOMIC_RELAXED);
      if (!(iteration % 8)) {
        sample_worker_cpu(self, slot);
        msleep(1);
      }
    }

#ifdef __riscv
  unsigned long value;

  asm volatile(".option push; .option arch, +d; fcvt.l.d %0, fs11; .option pop"
               : "=r"(value));
  ASSERT(value == slot + iterations / 2, "worker floating-point result");
#elif defined(__loongarch__)
  unsigned long value;

  asm volatile("ftintrz.l.d $fs7, $fs7; movfr2gr.d %0, $fs7" : "=r"(value));
  ASSERT(value == slot + iterations / 2, "worker floating-point result");
#elif defined(__mips__)
  unsigned long value;

  asm volatile(".set push; .set hardfloat; trunc.l.d $f24, $f24; "
               "dmfc1 %0, $f24; .set pop" : "=r"(value));
  ASSERT(value == slot + iterations / 2, "worker floating-point result");
#else
  ASSERT(value == slot + iterations * 0.5, "worker floating-point result");
#endif
#ifdef __aarch64__
  asm volatile("mrs %0, TPIDRRO_EL0" : "=r"(current_slot));
  if (!default_pset)
    ASSERT(current_slot == slot, "thread left its assigned CPU");
#endif
  if (default_pset)
    while (__atomic_load_n(&observed, __ATOMIC_RELAXED) != (1U << online) - 1)
      sample_worker_cpu(self, slot);

  __atomic_fetch_or(&finished, mask, __ATOMIC_RELEASE);
  ASSERT_RET(thread_terminate(self), "terminate worker");
  FAILURE("worker returned from self-termination");
}

static void
wait_mask(unsigned int *value, unsigned int mask)
{
  for (unsigned int attempt = 0; attempt < 500; attempt++)
    {
      if (__atomic_load_n(value, __ATOMIC_ACQUIRE) == mask)
        return;
      msleep(10);
    }
  ASSERT(__atomic_load_n(value, __ATOMIC_ACQUIRE) == mask, "SMP worker timeout");
}

int
main(int argc, char *argv[], int envc, char *envp[])
{
  processor_set_t sets[max_cpus];
  thread_t threads[max_cpus + 1];
  host_basic_info_data_t basic;
  processor_array_t processors;
  processor_set_name_t default_name = MACH_PORT_NULL;
  mach_msg_type_number_t count;
  mach_msg_type_number_t processor_count;
  integer_t slots[max_cpus];
  unsigned int mask = 0;
  unsigned int workers;
  vm_offset_t old_copy = 0;
  mach_msg_type_number_t old_copy_size = 0;
  int expected = 0;

  ASSERT((argc == 4 || (argc == 5 && strcmp(argv[4], "default") == 0)) &&
         mach_atoi((const unsigned char *) argv[3], &expected) > 0,
         "expected CPU count required");
  ASSERT(expected >= 1 && expected <= max_cpus, "unsupported test CPU count");
  default_pset = argc == 5;
  online = expected;
  workers = default_pset ? online : online - 1;
  if (default_pset)
    ASSERT_RET(processor_set_default(mach_host_self(), &default_name),
               "get the default processor set");
  count = HOST_BASIC_INFO_COUNT;
  ASSERT_RET(host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t) &basic,
                      &count), "read basic host info");
  ASSERT(basic.avail_cpus == expected, "host CPU count does not match QEMU");
  count = max_cpus;
  ASSERT_RET(host_info(mach_host_self(), HOST_PROCESSOR_SLOTS,
                      (host_info_t) slots, &count), "read online CPU slots");
  ASSERT(count == expected, "unexpected online slot count");
  for (unsigned int slot = 0; slot < count; slot++)
    ASSERT(slots[slot] == slot, "unexpected online CPU slot");

  ASSERT_RET(host_processors(host_priv(), &processors, &processor_count),
             "get processor control ports");
  ASSERT(processor_count == expected, "unexpected processor port count");
  for (unsigned int index = 0; index < processor_count; index++)
    {
      processor_basic_info_data_t info;
      mach_port_t host, name;
      count = PROCESSOR_BASIC_INFO_COUNT;
      ASSERT_RET(processor_info(processors[index], PROCESSOR_BASIC_INFO, &host,
                                (processor_info_t) &info, &count),
                 "get processor slot");
      ASSERT(info.running && info.slot_num >= 0 && info.slot_num < expected,
             "invalid processor slot");
      if (default_pset) {
        processor_set_name_t assigned;

        ASSERT_RET(processor_get_assignment(processors[index], &assigned),
                   "read the processor assignment");
        ASSERT(assigned == default_name, "processor is outside the default set");
        continue;
      }
      if (info.is_master)
        continue;
      ASSERT_RET(processor_set_create(host_priv(), &sets[info.slot_num], &name),
                 "create a dedicated set for the worker");
      ASSERT_RET(processor_assign(processors[index], sets[info.slot_num], TRUE),
                 "assign the non-boot CPU to its set");
      mask |= 1U << info.slot_num;
    }
  if (default_pset)
    mask = (1U << (workers + 1)) - 2;
  else
    ASSERT(mask == (1U << expected) - 2, "missing non-boot CPU");

  if (workers) {
    ASSERT_RET(vm_allocate(mach_task_self(), &shared_address, vm_page_size, TRUE),
               "allocate the shared TLB test page");
    *(volatile unsigned int *) shared_address = 1;
    ASSERT_RET(vm_read(mach_task_self(), shared_address, vm_page_size,
                       &old_copy, &old_copy_size), "retain the original mapping data");
    ASSERT(old_copy_size == vm_page_size, "unexpected TLB test copy size");
  }

  for (unsigned int slot = 1; slot <= workers; slot++)
    {
      if (!default_pset)
        ASSERT_RET(task_assign(mach_task_self(), sets[slot], FALSE),
                   "assign only new threads to the worker set");
      threads[slot] = test_thread_start(mach_task_self(), worker,
                                       (void *) (uintptr_t) slot);
    }
  if (!default_pset)
    ASSERT_RET(task_assign_default(mach_task_self(), FALSE), "restore the task set");

  wait_mask(&entered, mask);
  __atomic_store_n(&start, 1, __ATOMIC_RELEASE);
  if (workers) {
    vm_address_t replacement = shared_address;
    wait_mask(&old_mapping_seen, mask);
    ASSERT_RET(vm_deallocate(mach_task_self(), shared_address, vm_page_size),
               "remove the mapping while other CPUs use this address space");
    ASSERT_RET(vm_allocate(mach_task_self(), &replacement, vm_page_size, FALSE),
               "map a new page at the old virtual address");
    ASSERT(replacement == shared_address, "replacement used a different virtual address");
    *(volatile unsigned int *) replacement = 2;
    __atomic_store_n(&new_mapping_ready, 1, __ATOMIC_RELEASE);
  }
  wait_mask(&finished, mask);
  if (workers) {
    ASSERT(*(volatile unsigned int *) old_copy == 1, "remap changed the old copy");
    ASSERT_RET(vm_deallocate(mach_task_self(), old_copy, old_copy_size),
               "release the original TLB test data");
    ASSERT_RET(vm_deallocate(mach_task_self(), shared_address, vm_page_size),
               "release the replacement TLB test page");
  }
  ASSERT(__atomic_load_n(&total, __ATOMIC_RELAXED) == workers * iterations,
         "shared atomic count mismatch");
  for (unsigned int slot = 1; slot <= workers; slot++)
    wait_thread_terminated(threads[slot]);
  unsigned int sampled = __atomic_load_n(&observed, __ATOMIC_RELAXED);

  if (default_pset) {
    printf("Default processor set: unbound workers sampled CPU slots mask %#x\n", sampled);
    ASSERT(sampled == (1U << expected) - 1, "unbound workers did not reach all CPUs");
  } else {
    ASSERT(sampled == mask, "workers did not run on every dedicated CPU");
    printf("Verified %d online CPUs and worker execution on slots mask %#x\n",
           expected, sampled);
  }
  return 0;
}
