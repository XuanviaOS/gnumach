#include <string.h>
#include <i386/apic.h>
#include <i386/proc_reg.h>
#include <i386at/acpi_parse_apic.h>
#include <i386at/vtd_irq.h>
#include <intel/pmap.h>
#include <kern/debug.h>
#include <kern/printf.h>
#include <vm/vm_kern.h>

enum {
    VTD_CAP = 0x08,
    VTD_ECAP = 0x10,
    VTD_GCMD = 0x18,
    VTD_GSTS = 0x1c,
    VTD_IQT = 0x88,
    VTD_IQA = 0x90,
    VTD_IRTA = 0xb8,
    VTD_CAP_RWBF = 1u << 4,
    VTD_ECAP_QI = 1u << 1,
    VTD_ECAP_IR = 1u << 3,
    VTD_ECAP_EIM = 1u << 4,
    VTD_TRANSLATION = 1u << 31,
    VTD_ADVANCED_FAULT_LOG = 1u << 28,
    VTD_QI_ENABLE = 1u << 26,
    VTD_IR_ENABLE = 1u << 25,
    VTD_SET_IR_TABLE = 1u << 24,
    VTD_IRTA_EIME = 1u << 11,
    VTD_IRTA_SIZE_256 = 7,
    VTD_DESC_IEC = 4,
    VTD_DESC_WAIT = 5,
    VTD_WAIT_STORE = 1u << 5,
    VTD_IRTE_PRESENT = 1u,
    VTD_IRTE_LEVEL = 1u << 4,
    VTD_IRTE_SID_VERIFY = 1u << 18,
    VTD_ENTRIES = 256,
    VTD_SPIN_LIMIT = 1000000,
};

struct vtd_irte {
    uint32_t control;
    uint32_t destination;
    uint64_t source;
};

struct vtd_descriptor {
    uint64_t low, high;
};

_Static_assert(sizeof(struct vtd_irte) * VTD_ENTRIES == PAGE_SIZE, "IR table size");
_Static_assert(sizeof(struct vtd_descriptor) * VTD_ENTRIES == PAGE_SIZE, "QI queue size");
_Static_assert(NINTR <= VTD_ENTRIES, "I/O APIC routes fit in the remapping table");

struct vtd_irq_unit {
    struct vtd_irte ir_table[VTD_ENTRIES] __attribute__((aligned(PAGE_SIZE)));
    struct vtd_descriptor inv_queue[VTD_ENTRIES] __attribute__((aligned(PAGE_SIZE)));
    volatile uint32_t inv_complete __attribute__((aligned(64)));
    phys_addr_t ir_address, queue_address, completion_address;
    volatile uint32_t *registers;
    uint64_t mmio_address;
    unsigned int inv_tail;
};

static struct vtd_irq_unit units[MAX_IOAPICS];
static unsigned int unit_count;
static struct acpi_dmar_ioapic controllers[MAX_IOAPICS];
static struct vtd_irq_unit *controller_units[MAX_IOAPICS];
static struct vtd_irq_unit *irq_units[NINTR];

extern char *kernel_cmdline;

boolean_t
vtd_irq_requested(void)
{
    static const char option[] = "mach-irq-remap=on";
    const size_t length = sizeof option - 1;

    for (const char *arg = kernel_cmdline; *arg;) {
        if (strncmp(arg, option, length) == 0 && (arg[length] == ' ' || !arg[length]))
            return TRUE;
        while (*arg && *arg != ' ')
            arg++;
        while (*arg == ' ')
            arg++;
    }
    return FALSE;
}

static uint32_t
vtd_read(const struct vtd_irq_unit *unit, unsigned int offset)
{
    return unit->registers[offset / sizeof *unit->registers];
}

static void
vtd_write(struct vtd_irq_unit *unit, unsigned int offset, uint32_t value)
{
    unit->registers[offset / sizeof *unit->registers] = value;
}

static void
vtd_write_address(struct vtd_irq_unit *unit, unsigned int offset, uint64_t value)
{
    vtd_write(unit, offset + 4, value >> 32);
    vtd_write(unit, offset, value);
}

static void
vtd_publish(const volatile void *value)
{
    asm volatile("clflush (%0); mfence" : : "r" (value) : "memory");
}

static void
vtd_command(struct vtd_irq_unit *unit, uint32_t command, uint32_t status)
{
    vtd_write(unit, VTD_GCMD, command);
    for (unsigned int spin = 0; spin < VTD_SPIN_LIMIT; spin++) {
        if (vtd_read(unit, VTD_GSTS) & status)
            return;
        cpu_pause();
    }
    panic("VT-d: command %#x did not complete (status %#x)", command, vtd_read(unit, VTD_GSTS));
}

static void
vtd_invalidate(struct vtd_irq_unit *unit)
{
    unsigned int tail = unit->inv_tail;
    unsigned int next = (tail + 2) % VTD_ENTRIES;
    unit->inv_complete = 0;
    unit->inv_queue[tail] = (struct vtd_descriptor){VTD_DESC_IEC, 0};
    unit->inv_queue[tail + 1] = (struct vtd_descriptor){
        (1ull << 32) | VTD_WAIT_STORE | VTD_DESC_WAIT, unit->completion_address
    };
    vtd_publish(&unit->inv_complete);
    vtd_publish(&unit->inv_queue[tail]);
    vtd_publish(&unit->inv_queue[tail + 1]);
    vtd_write(unit, VTD_IQT, next * sizeof unit->inv_queue[0]);
    for (unsigned int spin = 0; spin < VTD_SPIN_LIMIT; spin++) {
        vtd_publish(&unit->inv_complete);
        if (unit->inv_complete == 1) {
            unit->inv_tail = next;
            return;
        }
        cpu_pause();
    }
    panic("VT-d: interrupt entry cache invalidation did not complete");
}

static void
vtd_prepare_unit(struct vtd_irq_unit *unit, unsigned int address_bits)
{
    unit->registers = kmem_map_aligned_table(unit->mmio_address, PAGE_SIZE,
                                           VM_PROT_READ | VM_PROT_WRITE);
    if (unit->registers == NULL)
        panic("VT-d: could not map remapping unit registers");

    uint32_t required = VTD_ECAP_QI | VTD_ECAP_IR | VTD_ECAP_EIM;
    if ((vtd_read(unit, VTD_ECAP) & required) != required
        || (vtd_read(unit, VTD_CAP) & VTD_CAP_RWBF))
        panic("VT-d: unsupported remapping unit capabilities");
    if (vtd_read(unit, VTD_GSTS) & (VTD_TRANSLATION | VTD_ADVANCED_FAULT_LOG
                                   | VTD_QI_ENABLE | VTD_IR_ENABLE))
        panic("VT-d: remapping unit is already in use");

    unit->ir_address = kvtophys((vm_offset_t)unit->ir_table);
    unit->queue_address = kvtophys((vm_offset_t)unit->inv_queue);
    unit->completion_address = kvtophys((vm_offset_t)&unit->inv_complete);
    uint64_t addresses = unit->ir_address | unit->queue_address | unit->completion_address;
    if (!unit->ir_address || !unit->queue_address || !unit->completion_address
        || ((unit->ir_address | unit->queue_address) & PAGE_MASK)
        || (address_bits < 64 && (addresses >> address_bits)))
        panic("VT-d: interrupt tables are outside the host address width");

    for (unsigned int entry = 0; entry < VTD_ENTRIES; entry++)
        vtd_publish(&unit->ir_table[entry]);
}

void
vtd_irq_prepare(void)
{
    unsigned int address_bits;
    unsigned int eax = 1, ebx, ecx = 0, edx;

    cpuid(eax, ebx, ecx, edx);
    if (!lapic_x2_mode || !(edx & (1u << 19)) || ((ebx >> 8) & 0xff) < 2)
        panic("VT-d: interrupt remapping requires x2APIC and CLFLUSH");
    int error = acpi_get_dmar_ioapics(controllers, &address_bits);
    if (error != ACPI_SUCCESS)
        panic("VT-d: unsupported DMAR interrupt topology (%s)", acpi_error_string(error));

    for (unsigned int controller = 0; controller < apic_get_num_ioapics(); controller++) {
        unsigned int index;
        for (index = 0; index < unit_count; index++)
            if (units[index].mmio_address == controllers[controller].registers)
                break;
        struct vtd_irq_unit *unit = &units[index];
        if (index == unit_count) {
            unit->mmio_address = controllers[controller].registers;
            vtd_prepare_unit(unit, address_bits);
            unit_count++;
        }
        controller_units[controller] = unit;
    }
}

void
vtd_irq_enable(void)
{
    for (unsigned int index = 0; index < unit_count; index++) {
        struct vtd_irq_unit *unit = &units[index];
        vtd_write_address(unit, VTD_IQA, unit->queue_address);
        vtd_write_address(unit, VTD_IQT, 0);
        vtd_command(unit, VTD_QI_ENABLE, VTD_QI_ENABLE);
        vtd_write_address(unit, VTD_IRTA, unit->ir_address | VTD_IRTA_EIME | VTD_IRTA_SIZE_256);
        vtd_command(unit, VTD_QI_ENABLE | VTD_SET_IR_TABLE, VTD_SET_IR_TABLE);
        vtd_invalidate(unit);
        vtd_command(unit, VTD_QI_ENABLE | VTD_IR_ENABLE, VTD_IR_ENABLE);
    }
    printf("IOAPIC: VT-d interrupt remapping enabled (%u unit(s))\n", unit_count);
}

void
vtd_irq_add(unsigned int irq, unsigned int controller, unsigned int vector,
            boolean_t level, uint32_t destination)
{
    struct vtd_irq_unit *unit = controller_units[controller];
    struct vtd_irte *entry = &unit->ir_table[irq];
    irq_units[irq] = unit;
    *entry = (struct vtd_irte){
        .control = (vector << 16) | (level ? VTD_IRTE_LEVEL : 0) | VTD_IRTE_PRESENT,
        .destination = destination,
        .source = VTD_IRTE_SID_VERIFY | controllers[controller].source_id,
    };
    vtd_publish(entry);
}

void
vtd_irq_move(unsigned int irq, uint32_t destination)
{
    struct vtd_irq_unit *unit = irq_units[irq];
    struct vtd_irte *entry = &unit->ir_table[irq];
    __atomic_store_n(&entry->destination, destination, __ATOMIC_RELAXED);
    vtd_publish(entry);
    vtd_invalidate(unit);
}
