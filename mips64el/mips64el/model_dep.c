#include <string.h>
#include <device/cons.h>
#include <device/virtio_blk.h>
#include <kern/ast.h>
#include <kern/bootstrap.h>
#include <kern/debug.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <kern/startup.h>
#include <mach/machine.h>
#include <mips64el/mach_param.h>
#include <mips64el/model_dep.h>
#include <mips64el/mp_desc.h>
#include <mips64el/percpu.h>
#include <mips64el/smp.h>
#include <mips64el/spl.h>
#include <vm/pmap.h>

#define MALTA_SOFT_RESET 0x1f000500UL
#define MALTA_COUNT_HZ 160000000U
#define MALTA_CLOCK_TICKS (MALTA_COUNT_HZ / HZ)
#if NCPUS > 1
#define MALTA_TIMER_TICKS (MALTA_COUNT_HZ / 1000)
#else
#define MALTA_TIMER_TICKS MALTA_CLOCK_TICKS
#endif
#define MALTA_PCI_CONFIG_ADDR 0x1be00cf8UL
#define MALTA_PCI_CONFIG_DATA 0x1be00cfcUL
#define MALTA_PCI_MEMORY_BASE 0x10000000UL
#define MALTA_PCI_MEMORY_SIZE 0x08000000UL

extern const char __exception_start[], __exception_end[];

const char *kernel_cmdline = "";
int spl_init;
#if NCPUS > 1
#include <kern/smp.h>

extern unsigned int mips_boot_limit;
extern char mips_boot_stacks[], mips_bsp_stack_top[];
static unsigned long requested_cpus;
#endif

static unsigned long
boot_parameter(const char *line, const char *name, unsigned int base)
{
  size_t length = strlen(name);
  unsigned long value = 0;

  while (*line && strncmp(line, name, length) != 0) {
    while (*line && *line != ' ')
      ++line;
    while (*line == ' ')
      ++line;
  }
  if (*line == '\0')
    return 0;

  line += length;
  while (*line && *line != ' ') {
    unsigned int digit;

    if (*line >= '0' && *line <= '9')
      digit = *line - '0';
    else if (*line >= 'a' && *line <= 'f')
      digit = *line - 'a' + 10;
    else
      return 0;
    if (digit >= base || value > ((unsigned long)-1 - digit) / base)
      return 0;
    value = value * base + digit;
    ++line;
  }
  return value;
}

boolean_t mips_has_userlocal;
boolean_t mips_has_fpu;

static void
install_vectors(boolean_t boot_cpu)
{
  size_t length = __exception_end - __exception_start;
  unsigned int synci_step;
  unsigned long hwrena = HWRENA_SYNCI_STEP;
  vm_offset_t offset;

  if (boot_cpu)
    memcpy((void *)DIRECT_MAP_VA_BASE, __exception_start, length);
  asm volatile ("rdhwr %0, $1" : "=r"(synci_step));
  if (synci_step != 0)
    for (offset = 0; offset < length; offset += synci_step)
      asm volatile ("synci 0(%0)" :: "r"(DIRECT_MAP_VA_BASE + offset) : "memory");
  asm volatile ("sync; ehb" ::: "memory");
  cp0_write_sel(CP0_PRID, CP0_EBASE_SEL, DIRECT_MAP_VA_BASE);
  cp0_write(CP0_CAUSE, 0);
  if (boot_cpu) {
    mips_has_fpu = (cp0_read(CP0_CONFIG) & CONFIG_MORE) &&
      (cp0_read_sel(CP0_CONFIG, 1) & CONFIG1_FPU);
    mips_has_userlocal = (cp0_read(CP0_CONFIG) & CONFIG_MORE) &&
      (cp0_read_sel(CP0_CONFIG, 1) & CONFIG_MORE) &&
      (cp0_read_sel(CP0_CONFIG, 2) & CONFIG_MORE) &&
      (cp0_read_sel(CP0_CONFIG, 3) & CONFIG3_USERLOCAL);
  }
  if (mips_has_userlocal)
    hwrena |= HWRENA_USERLOCAL;
  cp0_write(CP0_HWRENA, cp0_read(CP0_HWRENA) | hwrena);
  cp0_write(CP0_STATUS, STATUS_KX | STATUS_UX);
}

void
mips_boot(unsigned long argc, const int32_t *argv, const int32_t *envp,
          phys_addr_t ram_size)
{
  phys_addr_t mod_start;
  vm_size_t mod_size;

  if (ram_size > VM_PAGE_DIRECTMAP_LIMIT)
    ram_size = VM_PAGE_DIRECTMAP_LIMIT;
  if (argc > 1 && argv[1])
    kernel_cmdline = (const char *)(intptr_t)argv[1];

  mod_start = boot_parameter(kernel_cmdline, "rd_start=0x", 16);
  mod_size = boot_parameter(kernel_cmdline, "rd_size=", 10);
  if (mod_start >= DIRECT_MAP_VA_BASE && mod_size != 0) {
    mod_start -= DIRECT_MAP_VA_BASE;
    if (mod_start < ram_size && mod_size <= ram_size - mod_start) {
      bootstrap_initrd.mod_start = mod_start;
      bootstrap_initrd.mod_end = mod_start + mod_size;
    }
  }

  install_vectors(TRUE);
  init_percpu(0);
  pmap_bootstrap(ram_size);
  machine_slot[0].is_cpu = TRUE;
  machine_slot[0].cpu_type = CPU_TYPE_MIPS;
  machine_slot[0].cpu_subtype = CPU_SUBTYPE_MIPS_64R2;
#if NCPUS > 1
  percpu_assign(shutdown_stack, (vm_offset_t)mips_bsp_stack_top);
  requested_cpus = boot_parameter(kernel_cmdline, "mach-cpus=", 10);
  smp_set_numcpus(requested_cpus > 0 && requested_cpus <= NCPUS ? requested_cpus : 1);
  for (unsigned int slot = 1; slot < smp_get_numcpus(); slot++) {
    machine_slot[slot].is_cpu = TRUE;
    machine_slot[slot].cpu_type = CPU_TYPE_MIPS;
    machine_slot[slot].cpu_subtype = CPU_SUBTYPE_MIPS_64R2;
  }
  mips_pmap_online();
#endif
}

#if NCPUS > 1
void
mips_secondary_main(unsigned long slot)
{
  init_percpu(slot);
  percpu_assign(shutdown_stack, (vm_offset_t)mips_boot_stacks +
                (slot << MIPS_BOOT_STACK_SHIFT));
  install_vectors(FALSE);
  mips_tlb_init();
  mips_pmap_online();
  cpu_launch_first_thread(THREAD_NULL);
  __builtin_unreachable();
}

void
start_other_cpus(void)
{
  for (unsigned int slot = 1; slot < smp_get_numcpus(); slot++) {
    processor_t processor = cpu_to_processor(slot);
    uint32_t started = hpclock_read_counter();

    __atomic_store_n(&mips_boot_limit, slot + 1, __ATOMIC_RELEASE);
    for (;;) {
      spl_t spl = splsched();
      boolean_t running;

      processor_lock(processor);
      running = machine_slot[slot].running;
      processor_unlock(processor);
      splx(spl);
      if (running)
        break;
      if (hpclock_read_counter() - started > MALTA_COUNT_HZ * 2)
        panic("Malta CPU %u did not start; check mach-cpus= and QEMU -smp", slot);
      cpu_pause();
    }
  }
}

void
init_ast_check(const processor_t processor)
{
}

void
cause_ast_check(const processor_t processor)
{
}

kern_return_t
cpu_control(int cpu, const int *info, unsigned int count)
{
  return KERN_FAILURE;
}
#endif

void
machine_exec_boot_script(void)
{
  bootstrap_exec_initrd();
}

static volatile uint32_t *
pci_config(unsigned int function, unsigned int reg)
{
  *(volatile uint32_t *)(UNCACHED_MAP_VA_BASE + MALTA_PCI_CONFIG_ADDR) =
      (1U << 31) | (function << 8) | reg;
  __sync_synchronize();
  return (void *)(UNCACHED_MAP_VA_BASE + MALTA_PCI_CONFIG_DATA);
}

static uint32_t
pci_read_config(unsigned int function, unsigned int reg)
{
  return *pci_config(function, reg);
}

static void
pci_write_config(unsigned int function, unsigned int reg, uint32_t value)
{
  *pci_config(function, reg) = value;
  __sync_synchronize();
}

void
machine_init(void)
{
  extern const char version[];

  cninit();
  spl_init = TRUE;
  printf("%s\n", version);
  printf("Kernel command line: %s\n", kernel_cmdline);
#if NCPUS > 1
  if (requested_cpus > NCPUS)
    panic("Malta mach-cpus=%lu exceeds the configured limit of %u", requested_cpus, NCPUS);
#endif
  virtio_blk_pci_init(pci_read_config, pci_write_config,
                      MALTA_PCI_MEMORY_BASE, MALTA_PCI_MEMORY_SIZE);
}

uint32_t
hpclock_read_counter(void)
{
  return cp0_read(CP0_COUNT);
}

uint64_t
hpclock_ticks_to_nsec(uint32_t ticks)
{
  return (uint64_t)ticks * 1000000000 / MALTA_COUNT_HZ;
}

static void
mips_schedule_timer(void)
{
  uint32_t deadline;

  do {
    deadline = hpclock_read_counter() + MALTA_TIMER_TICKS;
    cp0_write(CP0_COMPARE, deadline);
  } while ((int32_t)(hpclock_read_counter() - deadline) >= 0);
}

void
startrtclock(void)
{
  struct percpu *cpu = _my_percpu();

  cpu->last_tick = hpclock_read_counter();
  mips_schedule_timer();
  cp0_write(CP0_STATUS, cp0_read(CP0_STATUS) | STATUS_IM7);
}

void
mips_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri)
{
  struct percpu *cpu = _my_percpu();
  uint32_t now = hpclock_read_counter();
  uint32_t elapsed = now - cpu->last_tick;

  mips_schedule_timer();
#if NCPUS > 1
  mips_poll_tlb();
#endif
  if (elapsed >= MALTA_CLOCK_TICKS) {
    cpu->last_tick = now - elapsed % MALTA_CLOCK_TICKS;
    while (elapsed >= MALTA_CLOCK_TICKS) {
      clock_interrupt(1000000 / HZ, user, basepri, pc);
      elapsed -= MALTA_CLOCK_TICKS;
    }
  }
  ast_check();
}

void
delay(int usec)
{
  uint32_t start = hpclock_read_counter();
  uint32_t duration = (uint32_t)usec * (MALTA_COUNT_HZ / 1000000);

  while (hpclock_read_counter() - start < duration)
    machine_relax();
}

void
machine_idle(int cpu)
{
  asm volatile ("wait" ::: "memory");
}

void
machine_relax(void)
{
  asm volatile ("nop");
}

void
halt_cpu(void)
{
  splhigh();
#if NCPUS > 1
  if (cpu_number() != master_cpu)
    mips_pmap_offline();
#endif
  for (;;)
    machine_idle(0);
}

void
halt_all_cpus(boolean_t reboot)
{
  if (reboot)
    *(volatile uint32_t *)(UNCACHED_MAP_VA_BASE + MALTA_SOFT_RESET) = 0x42;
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
