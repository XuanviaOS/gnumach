#include <string.h>
#include <device/cons.h>
#include <device/dtb.h>
#include <device/virtio_blk.h>
#include <kern/bootstrap.h>
#include <kern/debug.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <kern/smp.h>
#include <kern/startup.h>
#include <loongarch64/locore.h>
#include <loongarch64/loose_ends.h>
#include <loongarch64/mach_param.h>
#include <loongarch64/model_dep.h>
#include <loongarch64/mp_desc.h>
#include <loongarch64/percpu.h>
#include <loongarch64/smp.h>
#include <loongarch64/spl.h>
#include <mach/machine.h>
#include <vm/pmap.h>

#define VIRT_UART_BASE 0x1fe001e0UL
#define VIRT_PCI_CONFIG_BASE 0x20000000UL
#define VIRT_PCI_MEMORY_BASE 0x40000000UL
#define VIRT_PCI_MEMORY_SIZE 0x40000000UL
#define VIRT_GED_REGS 0x100e001cUL
#define EFI_SYSTEM_TABLE_SIGNATURE 0x5453595320494249ULL
#define TCFG_ENABLE 1
#define TCFG_PERIODIC 2

struct efi_system_table {
  uint64_t signature;
  uint32_t revision, header_size, crc32, reserved;
  uint64_t vendor;
  uint32_t firmware_revision;
  uint64_t console[6];
  uint64_t runtime_services, boot_services;
  uint64_t table_count;
  uint64_t tables;
};

struct efi_config_table {
  uint8_t guid[16];
  uint64_t address;
};

struct efi_initrd {
  uint64_t base;
  uint64_t size;
};

static const uint8_t fdt_guid[16] = {
  0xd5, 0x21, 0xb6, 0xb1, 0x9c, 0xf1, 0xa5, 0x41,
  0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0
};

static const uint8_t initrd_guid[16] = {
  0x27, 0xe4, 0x68, 0x55, 0xfc, 0x68, 0x3d, 0x4f,
  0xac, 0x74, 0xca, 0x55, 0x52, 0x31, 0xcc, 0x68
};

const char *kernel_cmdline = "";
int spl_init;
static uint64_t timebase_frequency;

#if NCPUS > 1
#define IOCSR_IPI_STATUS 0x1000
#define IOCSR_IPI_ENABLE 0x1004
#define IOCSR_IPI_CLEAR 0x100c
#define IOCSR_IPI_SEND 0x1040
#define IOCSR_MAILBOX_SEND 0x1048
#define IPI_BOOT 0
#define IPI_AST 1
#define IPI_TLB 2

static unsigned int hardware_ids[NCPUS];
static unsigned int tlb_generation;
static char shutdown_stacks[NCPUS][KERNEL_STACK_SIZE] __attribute__((aligned(16)));
extern void loongarch_secondary_entry(void);

static void
iocsr_write32(unsigned int reg, uint32_t value)
{
  asm volatile("iocsrwr.w %0, %1" :: "r"(value), "r"(reg) : "memory");
}

static uint32_t
iocsr_read32(unsigned int reg)
{
  uint32_t value;

  asm volatile("iocsrrd.w %0, %1" : "=r"(value) : "r"(reg) : "memory");
  return value;
}

static void
send_ipi(unsigned int slot, unsigned int vector)
{
  iocsr_write32(IOCSR_IPI_SEND, (1U << 31) | (hardware_ids[slot] << 16) | vector);
}

static void
send_mailbox(unsigned int slot, unsigned int box, uint64_t data)
{
  uint64_t routing = (1UL << 31) | (hardware_ids[slot] << 16) | (box << 3);

  asm volatile("iocsrwr.d %0, %1" :: "r"(routing | 4 | (data & (UINT64_MAX << 32))),
                "r"(IOCSR_MAILBOX_SEND) : "memory");
  asm volatile("iocsrwr.d %0, %1" :: "r"(routing | (data << 32)),
                "r"(IOCSR_MAILBOX_SEND) : "memory");
}

static void
loongarch_discover_cpus(void)
{
  struct dtb_node cpus = dtb_node_by_path("/cpus");
  struct dtb_node node;
  unsigned int count = 1;

  hardware_ids[0] = csr_read(CSR_CPUID) & 0x3ff;
  __atomic_store_n(percpu_ptr(unsigned int, tlb_online), 1, __ATOMIC_RELEASE);
  percpu_assign(shutdown_stack, (uintptr_t)shutdown_stacks[0] + KERNEL_STACK_SIZE);
  if (DTB_IS_SENTINEL(cpus))
    return;

  dtb_for_each_child(cpus, node) {
    struct dtb_prop type = dtb_node_find_prop(&node, "device_type");
    struct dtb_prop reg = dtb_node_find_prop(&node, "reg");
    struct dtb_prop status = dtb_node_find_prop(&node, "status");
    unsigned int slot;
    vm_size_t offset = 0;
    uint64_t id;

    if (DTB_IS_SENTINEL(type) || type.length != sizeof("cpu") ||
        memcmp(type.data, "cpu", sizeof("cpu")) != 0 ||
        node.address_cells != 1 || DTB_IS_SENTINEL(reg) || reg.length != 4 ||
        (!DTB_IS_SENTINEL(status) && (status.length != sizeof("okay") ||
         memcmp(status.data, "okay", sizeof("okay")) != 0)))
      continue;
    id = dtb_prop_read_cells(&reg, node.address_cells, &offset);
    if (id > 0x3ff)
      continue;
    for (slot = 0; slot < count && hardware_ids[slot] != id; slot++)
      ;
    if (slot < count)
      continue;
    hardware_ids[count] = id;
    machine_slot[count].is_cpu = TRUE;
    machine_slot[count].cpu_type = CPU_TYPE_LOONGARCH64;
    if (++count == NCPUS)
      break;
  }
  smp_set_numcpus(count);
}

void __attribute__((noreturn))
loongarch_secondary_main(unsigned long slot)
{
  init_percpu(slot);
  percpu_assign(shutdown_stack, (uintptr_t)shutdown_stacks[slot] + KERNEL_STACK_SIZE);
  csr_write(CSR_EENTRY, (vm_offset_t)loongarch_trap_entry);
  csr_write(CSR_TLBRENTRY, (vm_offset_t)loongarch_tlb_refill - DIRECT_MAP_VA_BASE);
  loongarch_tlb_init(kvtophys((vm_offset_t)kernel_pmap->root_table));
  iocsr_write32(IOCSR_IPI_CLEAR, ~0U);
  __atomic_store_n(percpu_ptr(unsigned int, tlb_online), 1, __ATOMIC_RELEASE);
  cpu_launch_first_thread(THREAD_NULL);
}

void
start_other_cpus(void)
{
  for (unsigned int slot = 1; slot < smp_get_numcpus(); slot++) {
    processor_t processor = cpu_to_processor(slot);
    uint32_t started = hpclock_read_counter();

    send_mailbox(slot, 1, (uintptr_t)shutdown_stacks[slot] + KERNEL_STACK_SIZE);
    send_mailbox(slot, 2, slot);
    send_mailbox(slot, 0, kvtophys((vm_offset_t)loongarch_secondary_entry));
    asm volatile("dbar 0" ::: "memory");
    send_ipi(slot, IPI_BOOT);
    for (;;) {
      spl_t spl = splsched();
      boolean_t running;

      processor_lock(processor);
      running = machine_slot[slot].running;
      processor_unlock(processor);
      splx(spl);
      if (running)
        break;
      if (hpclock_ticks_to_nsec(hpclock_read_counter() - started) >= 1000000000ULL)
        panic("LoongArch CPU %u did not start", hardware_ids[slot]);
      cpu_pause();
    }
  }
}

void
init_ast_check(const processor_t processor)
{
  iocsr_write32(IOCSR_IPI_ENABLE, (1U << IPI_AST) | (1U << IPI_TLB));
  csr_change(CSR_ECFG, LOONGARCH_IPI_IRQ, LOONGARCH_IPI_IRQ);
}

void
cause_ast_check(const processor_t processor)
{
  asm volatile("dbar 0" ::: "memory");
  send_ipi(processor->slot_num, IPI_AST);
}

kern_return_t
cpu_control(int cpu, const int *info, unsigned int count)
{
  return KERN_FAILURE;
}

void
loongarch_poll_tlb(void)
{
  struct percpu *cpu = _my_percpu();
  unsigned int request;

  if (cpu == NULL)
    return;
  request = __atomic_load_n(&cpu->tlb_request, __ATOMIC_ACQUIRE);
  if (__atomic_load_n(&cpu->tlb_ack, __ATOMIC_RELAXED) != request) {
    loongarch_tlb_flush();
    __atomic_store_n(&cpu->tlb_ack, request, __ATOMIC_RELEASE);
  }
}

void
loongarch_ipi_interrupt(void)
{
  uint32_t pending = iocsr_read32(IOCSR_IPI_STATUS);

  iocsr_write32(IOCSR_IPI_CLEAR, pending);
  loongarch_poll_tlb();
  if (pending & (1U << IPI_AST))
    ast_check();
}

void
loongarch_tlb_shootdown(void)
{
  unsigned int generation = ++tlb_generation;
  unsigned int current = cpu_number();

  for (unsigned int slot = 0; slot < smp_get_numcpus(); slot++) {
    struct percpu *cpu = &percpu_array[slot];

    if (slot != current && __atomic_load_n(&cpu->tlb_online, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&cpu->tlb_request, generation, __ATOMIC_RELEASE);
      send_ipi(slot, IPI_TLB);
      while (__atomic_load_n(&cpu->tlb_ack, __ATOMIC_ACQUIRE) != generation)
        cpu_pause();
    }
  }
}
#endif

static void __attribute__((noreturn))
boot_error(const char *message)
{
  volatile uint8_t *uart = (void *)(UNCACHED_MAP_VA_BASE + VIRT_UART_BASE);

  while (*message) {
    while (!(uart[5] & 0x20))
      machine_relax();
    uart[0] = *message++;
  }
  halt_cpu();
}

static const void *
efi_find_table(phys_addr_t address, const uint8_t guid[16])
{
  const struct efi_system_table *system = (const void *)phystokv(address);
  const struct efi_config_table *entry;
  uint64_t index;

  if (address == 0 || system->signature != EFI_SYSTEM_TABLE_SIGNATURE ||
      system->tables == 0 || system->table_count > 1024)
    return NULL;
  entry = (const void *)phystokv(system->tables);
  for (index = 0; index < system->table_count; ++index)
    if (entry[index].address != 0 &&
        memcmp(entry[index].guid, guid, sizeof(entry[index].guid)) == 0)
      return (const void *)phystokv(entry[index].address);
  return NULL;
}

void
loongarch_boot(unsigned long efi_boot, phys_addr_t args, phys_addr_t systab)
{
  dtb_t dtb = efi_find_table(systab, fdt_guid);
  const struct efi_initrd *initrd = efi_find_table(systab, initrd_guid);
  struct dtb_node root, node;
  boolean_t found = FALSE;

  if (dtb == NULL || dtb_load(dtb) != KERN_SUCCESS)
    boot_error("GNU Mach: missing LoongArch EFI device tree\r\n");

  csr_write(CSR_EENTRY, (vm_offset_t)loongarch_trap_entry);
  csr_write(CSR_TLBRENTRY, (vm_offset_t)loongarch_tlb_refill - DIRECT_MAP_VA_BASE);
  root = dtb_root_node();
  dtb_for_each_child(root, node) {
    struct dtb_prop kind = dtb_node_find_prop(&node, "device_type");

    if (!DTB_IS_SENTINEL(kind) && kind.length == sizeof("memory") &&
        memcmp(kind.data, "memory", sizeof("memory")) == 0) {
      struct dtb_prop reg = dtb_node_find_prop(&node, "reg");
      vm_size_t offset = 0;

      while (initrd && initrd->size && offset < reg.length) {
        phys_addr_t base = dtb_prop_read_cells(&reg, node.address_cells, &offset);
        vm_size_t size = dtb_prop_read_cells(&reg, node.size_cells, &offset);

        if (initrd->base >= base && initrd->base - base < size &&
            initrd->size <= size - (initrd->base - base) &&
            initrd->size <= (phys_addr_t)-1 - initrd->base) {
          bootstrap_initrd.mod_start = initrd->base;
          bootstrap_initrd.mod_end = initrd->base + initrd->size;
          break;
        }
      }
      pmap_discover_physical_memory(&node);
      found = TRUE;
    }
  }
  if (!found)
    boot_error("GNU Mach: no LoongArch RAM in boot device tree\r\n");
  if (initrd && initrd->size && !bootstrap_initrd.mod_end)
    boot_error("GNU Mach: invalid LoongArch EFI initrd range\r\n");

  pmap_bootstrap();
  init_percpu(0);
  machine_slot[0].is_cpu = TRUE;
  machine_slot[0].cpu_type = CPU_TYPE_LOONGARCH64;
#if NCPUS > 1
  loongarch_discover_cpus();
#endif
  if (efi_boot)
    kernel_cmdline = (const void *)phystokv(args);
}

static unsigned long
cpu_config(unsigned long index)
{
  unsigned long value;

  asm volatile ("cpucfg %0, %1" : "=r"(value) : "r"(index));
  return value;
}

boolean_t loongarch_has_double_float;

static volatile uint32_t *
pci_config(unsigned int function, unsigned int reg)
{
  return (void *)(UNCACHED_MAP_VA_BASE + VIRT_PCI_CONFIG_BASE +
                  function * 4096 + reg);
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
}

void
machine_init(void)
{
  extern const char version[];
  unsigned long factors = cpu_config(5);
  unsigned long divisor = factors >> 16 & 0xffff;

  cninit();
  spl_init = TRUE;
  printf("%s\n", version);
  printf("Kernel command line: %s\n", kernel_cmdline);
  if (divisor != 0)
    timebase_frequency = (uint64_t)cpu_config(4) * (factors & 0xffff) / divisor;
  if (timebase_frequency < HZ)
    panic("Invalid LoongArch timer frequency");
  loongarch_has_double_float =
    (cpu_config(2) & (CPUCFG2_FP | CPUCFG2_FPDP)) == (CPUCFG2_FP | CPUCFG2_FPDP);
  virtio_blk_pci_init(pci_read_config, pci_write_config,
                      VIRT_PCI_MEMORY_BASE, VIRT_PCI_MEMORY_SIZE);
}

static uint64_t
read_counter(void)
{
  uint64_t counter;

  asm volatile ("rdtime.d %0, $zero" : "=r"(counter));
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

void
startrtclock(void)
{
  percpu_assign(last_tick, read_counter());
  csr_write(CSR_TCFG, (timebase_frequency / HZ & ~3UL) | TCFG_ENABLE | TCFG_PERIODIC);
  csr_change(CSR_ECFG, LOONGARCH_TIMER_IRQ, LOONGARCH_TIMER_IRQ);
}

void
loongarch_timer_interrupt(boolean_t user, vm_offset_t pc, boolean_t basepri)
{
  uint64_t now = read_counter();
  uint64_t elapsed = now - percpu_get(uint64_t, last_tick);

  csr_write(CSR_TICLR, 1);
  percpu_assign(last_tick, now);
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
  asm volatile ("idle 0" ::: "memory");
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
  loongarch_pmap_offline();
#endif
  for (;;)
    machine_idle(0);
}

void
halt_all_cpus(boolean_t reboot)
{
  volatile uint8_t *ged = (void *)(UNCACHED_MAP_VA_BASE + VIRT_GED_REGS);

  if (reboot)
    ged[2] = 0x42;
  else
    ged[0] = (1 << 5) | (5 << 2);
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
