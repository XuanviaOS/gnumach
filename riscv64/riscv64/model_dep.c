#include <string.h>
#include <device/cons.h>
#include <device/dtb.h>
#include <device/virtio_blk.h>
#include <kern/ast.h>
#include <kern/bootstrap.h>
#include <kern/boot_script.h>
#include <kern/debug.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <kern/smp.h>
#include <kern/startup.h>
#include <mach/machine.h>
#include <riscv64/locore.h>
#include <riscv64/loose_ends.h>
#include <riscv64/mach_param.h>
#include <riscv64/model_dep.h>
#include <riscv64/mp_desc.h>
#include <riscv64/percpu.h>
#include <riscv64/proc_reg.h>
#include <riscv64/smp.h>
#include <vm/pmap.h>

const char *kernel_cmdline = "";
int spl_init;
static unsigned long timebase_frequency;
static unsigned long boot_hart;
boolean_t riscv_has_double_float;

#define SBI_EXT_BASE 0x10
#define SBI_EXT_TIME 0x54494d45
#define SBI_EXT_IPI 0x735049
#define SBI_EXT_RFENCE 0x52464e43
#define SBI_EXT_HSM 0x48534d
#define SBI_EXT_SRST 0x53525354

#if NCPUS > 1
static unsigned long hart_ids[NCPUS];
static unsigned int active_harts;
static char shutdown_stacks[NCPUS][KERNEL_STACK_SIZE] __attribute__((aligned(16)));
static struct secondary_context {
  unsigned long boot_satp, kernel_satp, stack, entry, slot;
} secondary_contexts[NCPUS - 1];

extern unsigned long riscv_secondary_satp;
extern void riscv_secondary_entry(void);
extern void riscv_secondary_high(void);
#endif

static boolean_t
hart_has_double_float(const struct dtb_node *cpu)
{
  struct dtb_prop prop = dtb_node_find_prop(cpu, "riscv,isa-extensions");
  const char *value = prop.data;
  size_t offset = 0;

  if (!DTB_IS_SENTINEL(prop)) {
    while (offset < prop.length) {
      size_t start = offset;

      while (offset < prop.length && value[offset] != '\0')
        ++offset;
      if (offset == prop.length)
        return FALSE;
      if (offset == start + 1 && value[start] == 'd')
        return TRUE;
      ++offset;
    }
    return FALSE;
  }

  prop = dtb_node_find_prop(cpu, "riscv,isa");
  value = prop.data;
  if (DTB_IS_SENTINEL(prop) || prop.length < 5 || memcmp(value, "rv64", 4))
    return FALSE;
  for (offset = 4; offset < prop.length && value[offset] != '\0'; ++offset) {
    if (value[offset] == 'z' || value[offset] == 's' || value[offset] == 'x')
      break;
    if (value[offset] == 'd' || value[offset] == 'g')
      return TRUE;
  }
  return FALSE;
}

struct sbi_ret {
  long error;
  unsigned long value;
};

static struct sbi_ret
sbi_call(unsigned long extension, unsigned long function,
         unsigned long arg0, unsigned long arg1, unsigned long arg2,
         unsigned long arg3)
{
  register unsigned long result asm("a0") = arg0;
  register unsigned long value asm("a1") = arg1;
  register unsigned long third asm("a2") = arg2;
  register unsigned long fourth asm("a3") = arg3;
  register unsigned long fid asm("a6") = function;
  register unsigned long eid asm("a7") = extension;

  asm volatile("ecall" : "+r"(result), "+r"(value)
               : "r"(third), "r"(fourth), "r"(fid), "r"(eid)
               : "memory");
  return (struct sbi_ret) { result, value };
}

#if NCPUS > 1
static boolean_t
sbi_probe(unsigned long extension)
{
  struct sbi_ret probe = sbi_call(SBI_EXT_BASE, 3, extension, 0, 0, 0);

  return probe.error == 0 && probe.value != 0;
}

static boolean_t
dtb_hart_id(const struct dtb_node *node, unsigned long *hart)
{
  struct dtb_prop reg = dtb_node_find_prop(node, "reg");
  struct dtb_prop status = dtb_node_find_prop(node, "status");
  struct dtb_prop type = dtb_node_find_prop(node, "device_type");
  vm_size_t offset = 0;

  if (DTB_IS_SENTINEL(type) || type.length != sizeof("cpu")
      || memcmp(type.data, "cpu", sizeof("cpu")) != 0
      || (node->address_cells != 1 && node->address_cells != 2)
      || DTB_IS_SENTINEL(reg) || reg.length != node->address_cells * 4)
    return FALSE;
  if (!DTB_IS_SENTINEL(status)
      && (status.length != sizeof("okay") || memcmp(status.data, "okay", sizeof("okay"))))
    return FALSE;
  *hart = dtb_prop_read_cells(&reg, node->address_cells, &offset);
  return TRUE;
}

static void
riscv_discover_harts(void)
{
  struct dtb_node cpus = dtb_node_by_path("/cpus");
  struct dtb_node node;
  unsigned int count = 1;
  boolean_t found = FALSE;

  hart_ids[0] = boot_hart;
  active_harts = 1;
  smp_set_numcpus(1);
  percpu_assign(shutdown_stack, (uintptr_t) shutdown_stacks[0] + KERNEL_STACK_SIZE);
  if (DTB_IS_SENTINEL(cpus) || !sbi_probe(SBI_EXT_HSM)
      || !sbi_probe(SBI_EXT_IPI) || !sbi_probe(SBI_EXT_RFENCE))
    return;

  dtb_for_each_child(cpus, node) {
    unsigned long hart;
    if (dtb_hart_id(&node, &hart) && hart == boot_hart) {
      riscv_has_double_float = hart_has_double_float(&node);
      found = TRUE;
      break;
    }
  }
  if (!found)
    return;

  dtb_for_each_child(cpus, node) {
    unsigned long hart;
    unsigned int cpu;

    if (!dtb_hart_id(&node, &hart) || hart_has_double_float(&node) != riscv_has_double_float)
      continue;
    for (cpu = 0; cpu < count && hart_ids[cpu] != hart; cpu++)
      ;
    if (cpu < count)
      continue;
    hart_ids[count] = hart;
    machine_slot[count].is_cpu = TRUE;
    machine_slot[count].cpu_type = CPU_TYPE_RISCV64;
    if (++count == NCPUS)
      break;
  }
  smp_set_numcpus(count);
}

void __attribute__((noreturn))
riscv_secondary_main(unsigned long cpu)
{
  sscratch_write(0);
  sstatus_write(sstatus_read() & ~SSTATUS_FS_MASK);
  stvec_write((vm_offset_t) riscv_trap_entry);
  init_percpu(cpu);
  percpu_assign(shutdown_stack, (uintptr_t) shutdown_stacks[cpu] + KERNEL_STACK_SIZE);
  __atomic_fetch_or(&active_harts, 1U << cpu, __ATOMIC_RELEASE);
  cpu_launch_first_thread(THREAD_NULL);
}

void
start_other_cpus(void)
{
  unsigned int count = smp_get_numcpus();

  for (unsigned int cpu = 1; cpu < count; cpu++) {
    struct secondary_context *context = &secondary_contexts[cpu - 1];
    uint32_t started;
    struct sbi_ret result;

    context->boot_satp = riscv_secondary_satp;
    context->kernel_satp = riscv_kernel_satp();
    context->stack = (uintptr_t) shutdown_stacks[cpu] + KERNEL_STACK_SIZE;
    context->entry = (uintptr_t) riscv_secondary_high;
    context->slot = cpu;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    result = sbi_call(SBI_EXT_HSM, 0, hart_ids[cpu],
                      kvtophys((vm_offset_t) riscv_secondary_entry),
                      kvtophys((vm_offset_t) context), 0);
    if (result.error != 0) {
      printf("RISC-V hart %lu: SBI hart_start failed (%ld)\n", hart_ids[cpu], result.error);
      machine_slot[cpu].is_cpu = FALSE;
      continue;
    }
    started = hpclock_read_counter();
    for (;;) {
      processor_t processor = cpu_to_processor(cpu);
      spl_t spl = splsched();
      boolean_t running;

      processor_lock(processor);
      running = machine_slot[cpu].running;
      processor_unlock(processor);
      splx(spl);
      if (running)
        break;
      if (hpclock_ticks_to_nsec(hpclock_read_counter() - started) >= 1000000000ULL)
        panic("RISC-V hart %lu: timed out starting hart", hart_ids[cpu]);
      cpu_pause();
    }
  }
}

void
init_ast_check(const processor_t processor)
{
  asm volatile("csrsi sie, 2" ::: "memory");
}

void
cause_ast_check(const processor_t processor)
{
  unsigned int cpu = processor->slot_num;

  __atomic_thread_fence(__ATOMIC_RELEASE);
  if (sbi_call(SBI_EXT_IPI, 0, 1, hart_ids[cpu], 0, 0).error != 0)
    panic("RISC-V hart %lu: SBI send_ipi failed", hart_ids[cpu]);
}

void
riscv_ast_interrupt(void)
{
  asm volatile("csrci sip, 2" ::: "memory");
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  ast_check();
}

kern_return_t
cpu_control(int cpu, const int *info, unsigned int count)
{
  return KERN_FAILURE;
}

void
riscv_remote_tlb_flush(vm_offset_t address, vm_size_t size)
{
  unsigned int cpus = __atomic_load_n(&active_harts, __ATOMIC_ACQUIRE);

  cpus &= ~(1U << cpu_number());
  if (cpus == 0)
    return;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (unsigned int cpu = 0; cpus != 0; cpus >>= 1, cpu++)
    if ((cpus & 1) && sbi_call(SBI_EXT_RFENCE, 1, 1, hart_ids[cpu], address, size).error != 0)
      panic("RISC-V hart %lu: SBI remote_sfence_vma failed", hart_ids[cpu]);
}
#endif

void
c_boot_entry(unsigned long hart, dtb_t dtb)
{
  struct dtb_node root, node;
  struct dtb_prop prop;
  boolean_t found = FALSE;

  if (dtb_load(dtb) != KERN_SUCCESS)
    panic("Invalid RISC-V boot device tree");

  boot_hart = hart;
  root = dtb_root_node();
  dtb_for_each_child(root, node) {
    prop = dtb_node_find_prop(&node, "device_type");
    if (!DTB_IS_SENTINEL(prop) && prop.length == sizeof("memory") &&
        memcmp(prop.data, "memory", sizeof("memory")) == 0) {
      pmap_discover_physical_memory(&node);
      found = TRUE;
    }
  }
  if (!found)
    panic("No RAM in RISC-V boot device tree");

  bootstrap_read_fdt_initrd();
  pmap_bootstrap();
  if (dtb_load((dtb_t)phystokv(dtb)) != KERN_SUCCESS)
    panic("Invalid mapped RISC-V boot device tree");
}

void
riscv_boot_high(void)
{
  struct dtb_node chosen = dtb_node_by_path("/chosen");

  sscratch_write(0);
  sstatus_write(sstatus_read() & ~SSTATUS_FS_MASK);
  stvec_write((vm_offset_t)riscv_trap_entry);
  init_percpu(0);
  machine_slot[0].is_cpu = TRUE;
  machine_slot[0].cpu_type = CPU_TYPE_RISCV64;
#if NCPUS > 1
  riscv_discover_harts();
#endif
  kernel_cmdline = "";
  if (!DTB_IS_SENTINEL(chosen)) {
    struct dtb_prop args = dtb_node_find_prop(&chosen, "bootargs");

    if (!DTB_IS_SENTINEL(args) && args.length != 0 &&
        ((const char *)args.data)[args.length - 1] == '\0')
      kernel_cmdline = args.data;
  }
}

void
machine_init(void)
{
  extern const char version[];
  struct dtb_node cpus = dtb_node_by_path("/cpus");
  struct dtb_node cpu;
  struct dtb_prop timebase;
  vm_size_t offset = 0;

  cninit();
  spl_init = TRUE;
  printf("%s\n", version);
  printf("Kernel command line: %s\n", kernel_cmdline);
  virtio_blk_mmio_init();
  if (DTB_IS_SENTINEL(cpus))
    panic("No /cpus in RISC-V device tree");
  timebase = dtb_node_find_prop(&cpus, "timebase-frequency");
  if (DTB_IS_SENTINEL(timebase) || timebase.length != 4)
    panic("No RISC-V timebase frequency");
  timebase_frequency = dtb_prop_read_cells(&timebase, 1, &offset);
  if (timebase_frequency < HZ)
    panic("Invalid RISC-V timebase frequency");

  dtb_for_each_child(cpus, cpu) {
    struct dtb_prop reg = dtb_node_find_prop(&cpu, "reg");

    offset = 0;
    if ((cpu.address_cells == 1 || cpu.address_cells == 2) &&
        !DTB_IS_SENTINEL(reg) && reg.length == cpu.address_cells * 4 &&
        dtb_prop_read_cells(&reg, cpu.address_cells, &offset) == boot_hart) {
      riscv_has_double_float = hart_has_double_float(&cpu);
      break;
    }
  }
}

static uint64_t
read_counter(void)
{
  uint64_t counter;

  asm volatile("rdtime %0" : "=r"(counter));
  return counter;
}

uint32_t
hpclock_read_counter(void)
{
  return read_counter();
}

uint64_t
hpclock_ticks_to_nsec(uint32_t ticks)
{
  return timebase_frequency ? ticks * 1000000000ULL / timebase_frequency : 0;
}

static void
set_timer(uint64_t deadline)
{
  if (sbi_call(SBI_EXT_TIME, 0, deadline, 0, 0, 0).error != 0)
    panic("SBI TIME extension failed");
}

void
startrtclock(void)
{
  uint64_t now = read_counter();

  percpu_assign(last_tick, now);
  set_timer(now + timebase_frequency / HZ);
  asm volatile("csrs sie, %0" :: "r"(1UL << 5) : "memory");
}

void
riscv_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri)
{
  uint64_t now = read_counter();
  uint64_t elapsed = now - percpu_get(uint64_t, last_tick);

  percpu_assign(last_tick, now);
  set_timer(now + timebase_frequency / HZ);
  clock_interrupt(elapsed * 1000000 / timebase_frequency, user, basepri, pc);
}

void
delay(int usec)
{
  uint64_t start = read_counter();
  uint64_t duration = (uint64_t)usec * timebase_frequency / 1000000;

  while (read_counter() - start < duration)
    machine_relax();
}

void
machine_idle(int cpu)
{
  asm volatile("wfi" ::: "memory");
}

void
machine_relax(void)
{
  asm volatile("nop");
}

void
halt_cpu(void)
{
  splhigh();
  csr_write(sie, 0);
#if NCPUS > 1
  __atomic_fetch_and(&active_harts, ~(1U << cpu_number()), __ATOMIC_RELEASE);
  sbi_call(SBI_EXT_HSM, 1, 0, 0, 0, 0);
#endif
  for (;;)
    machine_idle(0);
}

void
halt_all_cpus(boolean_t reboot)
{
  sbi_call(SBI_EXT_SRST, 0, reboot ? 1 : 0, 0, 0, 0);
  halt_cpu();
}

void
resettodr(void)
{
}

vm_offset_t
timemmap(dev_t dev, vm_offset_t off, vm_prot_t prot)
{
  extern time_value_t *mtime;

  if (prot != VM_PROT_READ || off != 0)
    return (vm_offset_t)-1;
  return pmap_extract(kernel_pmap, (vm_offset_t)mtime);
}

vm_offset_t
memmmap(dev_t dev, vm_offset_t off, vm_prot_t prot)
{
  return page_aligned(off) ? off : (vm_offset_t)-1;
}
