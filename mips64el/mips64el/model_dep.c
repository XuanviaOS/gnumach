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
#include <mips64el/autoconf.h>
#include <mips64el/mach_param.h>
#include <mips64el/model_dep.h>
#include <mips64el/mp_desc.h>
#include <mips64el/percpu.h>
#include <mips64el/smp.h>
#include <mips64el/spl.h>
#include <vm/pmap.h>

#define MALTA_SOFT_RESET 0x1f000500UL
#define MALTA_COUNT_HZ 160000000U
#define MALTA_PCI_CONFIG_ADDR 0x1be00cf8UL
#define MALTA_PCI_CONFIG_DATA 0x1be00cfcUL
#define MALTA_PCI_MEMORY_BASE 0x10000000UL
#define MALTA_PCI_MEMORY_SIZE 0x08000000UL
#define LOONGSON3_VIRT_COUNT_HZ 100000000U
#define LOONGSON3_VIRT_BOOTROM_PARAMS 0x1fc01000UL
#define LOONGSON3_VIRT_PCI_CONFIG 0x1a000000UL
#define LOONGSON3_VIRT_PCI_MEMORY_BASE 0x40000000UL
#define LOONGSON3_VIRT_PCI_MEMORY_SIZE 0x40000000UL
#define LOONGSON3_VIRT_POWER 0x10080010UL
#define LOONGSON_RAM_LOW 1U
#define LOONGSON_MAX_MEM_ENTRIES 128U
#define XKPHYS_CACHED_BASE 0x9800000000000000UL

struct loongson_memory_entry {
  uint32_t node;
  uint32_t type;
  uint64_t start;
  uint32_t size_mib;
} __attribute__((packed));

struct loongson_memory_map {
  uint16_t version;
  uint32_t count;
  uint32_t frequency;
  struct loongson_memory_entry entries[LOONGSON_MAX_MEM_ENTRIES];
} __attribute__((packed));

struct loongson_boot_params {
  uint64_t mps, acpi, acpi20;
  uint16_t smbios_version;
  uint64_t video_bios;
  uint64_t memory_offset;
};

extern const char __exception_start[], __exception_end[];

const char *kernel_cmdline = "";
static char boot_command[1024];
static boolean_t loongson3_virt;
static uint32_t count_hz = MALTA_COUNT_HZ;
int spl_init;
#if NCPUS > 1
#include <kern/smp.h>

extern unsigned int mips_boot_limit;
extern char mips_boot_stacks[], mips_bsp_stack_top[];
static unsigned long requested_cpus;
#endif

static const char *
find_boot_parameter(const char *name)
{
  const char *line = kernel_cmdline;
  size_t length = strlen(name);

  while (*line == ' ')
    ++line;
  while (*line && strncmp(line, name, length) != 0) {
    while (*line && *line != ' ')
      ++line;
    while (*line == ' ')
      ++line;
  }
  return *line ? line + length : NULL;
}

static unsigned long
boot_parameter(const char *name)
{
  const char *line = find_boot_parameter(name);
  unsigned int base = 10;
  unsigned long value = 0;

  if (!line)
    return 0;
  if (line[0] == '0' && line[1] == 'x') {
    line += 2;
    base = 16;
  }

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

static phys_addr_t
boot_phys_address(vm_offset_t address)
{
  if (address >= DIRECT_MAP_VA_BASE && address < UNCACHED_MAP_VA_BASE)
    return address - DIRECT_MAP_VA_BASE;
  if (address >= XKPHYS_CACHED_BASE && address - XKPHYS_CACHED_BASE < VM_PAGE_DIRECTMAP_LIMIT)
    return address - XKPHYS_CACHED_BASE;
  return address;
}

static boolean_t
copy_boot_command(unsigned long argc, vm_offset_t args)
{
  const int32_t *argv;
  phys_addr_t arg_phys;
  size_t length = 0;

  if (argc <= 1)
    return TRUE;
  if (!(args >> 32))
    args = (vm_offset_t)(intptr_t)(int32_t)args;
  arg_phys = boot_phys_address(args);
  if (arg_phys >= VM_PAGE_DIRECTMAP_LIMIT || arg_phys % sizeof(*argv) != 0 ||
      argc > (VM_PAGE_DIRECTMAP_LIMIT - arg_phys) / sizeof(*argv) || argc > 128)
    return FALSE;
  argv = (const void *)phystokv(arg_phys);

  for (unsigned int arg = 1; arg < argc; ++arg) {
    phys_addr_t start = boot_phys_address((vm_offset_t)(intptr_t)argv[arg]);
    const char *text = (const void *)phystokv(start);

    if (!start || start >= VM_PAGE_DIRECTMAP_LIMIT)
      return FALSE;
    if (arg > 1) {
      if (length >= sizeof(boot_command) - 1)
        return FALSE;
      boot_command[length++] = ' ';
    }
    for (; start < VM_PAGE_DIRECTMAP_LIMIT && *text; ++start, ++text) {
      if (length >= sizeof(boot_command) - 1)
        return FALSE;
      boot_command[length++] = *text;
    }
    if (start == VM_PAGE_DIRECTMAP_LIMIT)
      return FALSE;
  }
  boot_command[length] = '\0';
  kernel_cmdline = boot_command;
  return TRUE;
}

static boolean_t
loongson_usable_ram(vm_offset_t params_address, phys_addr_t *start, phys_addr_t *end)
{
  extern const char _end[];
  phys_addr_t kernel_end = (vm_offset_t)_end - DIRECT_MAP_VA_BASE;
  phys_addr_t params_phys = boot_phys_address(params_address);
  const struct loongson_boot_params *params;
  const struct loongson_memory_map *map;
  vm_offset_t map_offset = offsetof(struct loongson_boot_params, memory_offset);

  if (params_phys == LOONGSON3_VIRT_BOOTROM_PARAMS) {
    *end = VM_PAGE_DIRECTMAP_LIMIT;
    return TRUE;
  }
  if (!params_phys || params_phys % sizeof(uint64_t) ||
      params_phys > VM_PAGE_DIRECTMAP_LIMIT - sizeof(*params))
    return FALSE;
  params = (const void *)phystokv(params_phys);
  map_offset += params_phys;
  if (!params->memory_offset || map_offset > VM_PAGE_DIRECTMAP_LIMIT - sizeof(*map) ||
      params->memory_offset > VM_PAGE_DIRECTMAP_LIMIT - sizeof(*map) - map_offset)
    return FALSE;
  map = (const void *)phystokv(map_offset + params->memory_offset);
  if (map->count > LOONGSON_MAX_MEM_ENTRIES)
    return FALSE;

  *end = 0;
  for (unsigned int index = 0; index < map->count; ++index) {
    const struct loongson_memory_entry *entry = &map->entries[index];
    phys_addr_t low = entry->start;
    phys_addr_t high = low + ((uint64_t)entry->size_mib << 20);

    if (entry->node != 0 || entry->type != LOONGSON_RAM_LOW ||
        low >= high || high > VM_PAGE_DIRECTMAP_LIMIT)
      continue;
    if (low < kernel_end)
      low = kernel_end;
    if (low < high && high - low > *end - *start) {
      *start = low;
      *end = high;
    }
  }
  return *end != 0;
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

boolean_t
mips_boot(unsigned long argc, vm_offset_t argv, vm_offset_t platform_data,
          phys_addr_t ram_size)
{
  static const char board[] = "loongson3-virt";
  const char *platform;
  phys_addr_t ram_start = 0;
  phys_addr_t mod_start;
  vm_size_t mod_size;

  if (!copy_boot_command(argc, argv))
    return FALSE;
  platform = find_boot_parameter("mach-platform=");
  if (platform && !strncmp(platform, board, sizeof(board) - 1) &&
      (platform[sizeof(board) - 1] == ' ' || platform[sizeof(board) - 1] == '\0')) {
    loongson3_virt = TRUE;
    count_hz = LOONGSON3_VIRT_COUNT_HZ;
    mips_configure_loongson3_virt_console();
    if (!loongson_usable_ram(platform_data, &ram_start, &ram_size))
      return FALSE;
  }
  if (ram_size > VM_PAGE_DIRECTMAP_LIMIT)
    ram_size = VM_PAGE_DIRECTMAP_LIMIT;
  if (!ram_size)
    return FALSE;

  mod_start = boot_phys_address(boot_parameter("rd_start="));
  mod_size = boot_parameter("rd_size=");
  if (mod_start != 0 && mod_start < ram_size && mod_size <= ram_size - mod_start) {
    bootstrap_initrd.mod_start = mod_start;
    bootstrap_initrd.mod_end = mod_start + mod_size;
  }

  install_vectors(TRUE);
  init_percpu(0);
  pmap_bootstrap(ram_start, ram_size);
  machine_slot[0].is_cpu = TRUE;
  machine_slot[0].cpu_type = CPU_TYPE_MIPS;
  machine_slot[0].cpu_subtype = CPU_SUBTYPE_MIPS_64R2;
#if NCPUS > 1
  percpu_assign(shutdown_stack, (vm_offset_t)mips_bsp_stack_top);
  requested_cpus = boot_parameter("mach-cpus=");
  if (loongson3_virt)
    requested_cpus = 1;
  smp_set_numcpus(requested_cpus > 0 && requested_cpus <= NCPUS ? requested_cpus : 1);
  for (unsigned int slot = 1; slot < smp_get_numcpus(); slot++) {
    machine_slot[slot].is_cpu = TRUE;
    machine_slot[slot].cpu_type = CPU_TYPE_MIPS;
    machine_slot[slot].cpu_subtype = CPU_SUBTYPE_MIPS_64R2;
  }
  mips_pmap_online();
#endif
  return TRUE;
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
  if (loongson3_virt)
    return (void *)phystokv_uncached(LOONGSON3_VIRT_PCI_CONFIG + (function << 12) + reg);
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
  printf("Platform: %s\n", loongson3_virt ? "Loongson 3 virt" : "Malta");
  printf("Kernel command line: %s\n", kernel_cmdline);
#if NCPUS > 1
  if (requested_cpus > NCPUS)
    panic("Malta mach-cpus=%lu exceeds the configured limit of %u", requested_cpus, NCPUS);
#endif
  virtio_blk_pci_init(pci_read_config, pci_write_config,
                      loongson3_virt ? LOONGSON3_VIRT_PCI_MEMORY_BASE : MALTA_PCI_MEMORY_BASE,
                      loongson3_virt ? LOONGSON3_VIRT_PCI_MEMORY_SIZE : MALTA_PCI_MEMORY_SIZE);
}

uint32_t
hpclock_read_counter(void)
{
  return cp0_read(CP0_COUNT);
}

uint64_t
hpclock_ticks_to_nsec(uint32_t ticks)
{
  return (uint64_t)ticks * 1000000000 / count_hz;
}

static void
mips_schedule_timer(void)
{
  uint32_t deadline;

  do {
#if NCPUS > 1
    deadline = hpclock_read_counter() + count_hz / 1000;
#else
    deadline = hpclock_read_counter() + count_hz / HZ;
#endif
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
  uint32_t tick_period = count_hz / HZ;

  mips_schedule_timer();
#if NCPUS > 1
  mips_poll_tlb();
#endif
  if (elapsed >= tick_period) {
    cpu->last_tick = now - elapsed % tick_period;
    while (elapsed >= tick_period) {
      clock_interrupt(1000000 / HZ, user, basepri, pc);
      elapsed -= tick_period;
    }
  }
  ast_check();
}

void
delay(int usec)
{
  uint32_t start = hpclock_read_counter();
  uint32_t duration = (uint32_t)usec * (count_hz / 1000000);

  while (hpclock_read_counter() - start < duration)
    machine_relax();
}

void
machine_idle(int cpu)
{
#if NCPUS > 1
  if (smp_get_numcpus() > 1) {
    cpu_pause();
    return;
  }
#endif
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
    asm volatile ("wait" ::: "memory");
}

void
halt_all_cpus(boolean_t reboot)
{
  if (loongson3_virt)
    *(volatile uint8_t *)phystokv_uncached(LOONGSON3_VIRT_POWER) = reboot ? 0 : 0xff;
  else if (reboot)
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
