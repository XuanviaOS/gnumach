#include <string.h>
#include <device/cons.h>
#include <device/dtb.h>
#include <device/virtio_blk.h>
#include <kern/bootstrap.h>
#include <kern/boot_script.h>
#include <kern/debug.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <mach/machine.h>
#include <riscv64/locore.h>
#include <riscv64/loose_ends.h>
#include <riscv64/mach_param.h>
#include <riscv64/model_dep.h>
#include <riscv64/percpu.h>
#include <riscv64/proc_reg.h>
#include <vm/pmap.h>

const char *kernel_cmdline = "";
int spl_init;
static unsigned long timebase_frequency;
static uint64_t last_tick;
static unsigned long boot_hart;
boolean_t riscv_has_double_float;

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

static long
sbi_call(unsigned long extension, unsigned long function,
         unsigned long arg0, unsigned long arg1)
{
  register unsigned long result asm("a0") = arg0;
  register unsigned long value asm("a1") = arg1;
  register unsigned long fid asm("a6") = function;
  register unsigned long eid asm("a7") = extension;

  asm volatile("ecall" : "+r"(result), "+r"(value) : "r"(fid), "r"(eid)
               : "memory");
  return result;
}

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
  if (sbi_call(0x54494d45, 0, deadline, 0) != 0)
    panic("SBI TIME extension failed");
}

void
startrtclock(void)
{
  last_tick = read_counter();
  set_timer(last_tick + timebase_frequency / HZ);
  asm volatile("csrs sie, %0" :: "r"(1UL << 5) : "memory");
}

void
riscv_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri)
{
  uint64_t now = read_counter();
  uint64_t elapsed = now - last_tick;

  last_tick = now;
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
  for (;;)
    machine_idle(0);
}

void
halt_all_cpus(boolean_t reboot)
{
  sbi_call(0x53525354, 0, reboot ? 1 : 0, 0);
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
