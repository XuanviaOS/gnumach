/* apic.c - APIC controller management for Mach.
   Copyright (C) 2020 Free Software Foundation, Inc.
   Written by Almudena Garcia Jurado-Centurion

   This file is part of GNU Mach.

   GNU Mach is free software; you can redistribute it and/or modify it
   under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   GNU Mach is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA. */

#include <i386/apic.h>
#include <i386/cpu.h>
#include <i386/msr.h>
#include <i386at/idt.h>
#include <string.h>
#include <vm/vm_kern.h>
#include <kern/printf.h>

/*
 * Period of HPET timer in nanoseconds
 */
uint32_t hpet_period_nsec;

/*
 * This dummy structure is needed so that CPU_NUMBER can be called
 * before the lapic pointer is initialized to point to the real Local Apic.
 * It causes the apic_id to be faked as 0, which is the master processor.
 */
static ApicLocalUnit dummy_lapic = {0};
static volatile ApicLocalUnit* lapic = &dummy_lapic;
uint32_t cpu_apic_ids[NCPUS];
unsigned int cpu_apic_count;
int lapic_x2_mode;

ApicInfo apic_data;

/* xAPIC: This is supposed to be an 8 bit mask.  On some platforms it needs to be a
 * lower 4 bit mask because the chipset only matches on 4 bits of the id when doing IPIs.
 * The cpuid accessor and lapic may report full 8 bit id so always & with this mask when
 * reading the APIC id.  Increases to 8 bits if no workaround is required.
*/
uint8_t apic_id_mask = 0xf;

/*
 * apic_lapic_init: initialize lapic pointer to the memory common address.
 * Receives as input a pointer to the virtual memory address, previously mapped in a page.
 */
void
apic_lapic_init(ApicLocalUnit* lapic_ptr)
{
    lapic = lapic_ptr;
}

/*
 * apic_add_cpu: add a new lapic/cpu entry to the cpu_lapic list.
 * Receives as input the lapic's APIC ID.
 * Returns 0 if accepted, -1 if the list is full.
 */
int
apic_add_cpu(uint32_t apic_id)
{
    for (unsigned int cpu = 0; cpu < cpu_apic_count; cpu++)
        if (cpu_apic_ids[cpu] == apic_id)
            return 0;

    if (cpu_apic_count == NCPUS)
        return -1;

    cpu_apic_ids[cpu_apic_count++] = apic_id;

    return 0;
}

/*
 * apic_add_ioapic: add a new ioapic entry to the ioapic list.
 * Receives as input an ioapic_data structure, filled with the IOAPIC entry's data.
 */
void
apic_add_ioapic(IoApicData ioapic)
{
    if (ioapic.ngsis > 120 || ioapic.gsi_base > UINT32_MAX - (ioapic.ngsis - 1)
        || apic_data.nioapics == MAX_IOAPICS) {
        printf("APIC: ignoring invalid or excess IOAPIC %u\n", ioapic.apic_id);
        return;
    }
    for (unsigned int index = 0; index < apic_data.nioapics; index++) {
        const IoApicData *other = &apic_data.ioapic_list[index];
        if (ioapic.addr == other->addr
            || (ioapic.gsi_base <= other->gsi_base + other->ngsis - 1
                && other->gsi_base <= ioapic.gsi_base + ioapic.ngsis - 1)) {
            printf("APIC: ignoring overlapping IOAPIC %u\n", ioapic.apic_id);
            return;
        }
    }
    apic_data.ioapic_list[apic_data.nioapics] = ioapic;
    apic_data.nioapics++;
}

/*
 * apic_add_irq_override: add a new IRQ to the irq_override list.
 * Receives as input an irq_override_data structure, filled with the IRQ entry's data.
 */
void
apic_add_irq_override(IrqOverrideData irq_over)
{
    if (irq_over.bus != 0 || irq_over.irq >= 16
        || (irq_over.flags & APIC_IRQ_OVERRIDE_POLARITY_MASK) == 2
        || (irq_over.flags & APIC_IRQ_OVERRIDE_TRIGGER_MASK) == 8
        || apic_data.nirqoverride == MAX_IRQ_OVERRIDE)
        return;
    for (int index = 0; index < apic_data.nirqoverride; index++)
        if (apic_data.irq_override_list[index].irq == irq_over.irq
            || apic_data.irq_override_list[index].gsi == irq_over.gsi)
            return;
    apic_data.irq_override_list[apic_data.nirqoverride] = irq_over;
    apic_data.nirqoverride++;
}

IrqOverrideData *
acpi_get_irq_override(uint8_t pin)
{
    int i;

    for (i = 0; i < apic_data.nirqoverride; i++) {
        if (apic_data.irq_override_list[i].irq == pin) {
            return &apic_data.irq_override_list[i];
        }
    }
    return NULL;
}

/*
 * apic_get_cpu_apic_id: returns the apic_id of a cpu.
 * Receives as input the kernel ID of a CPU.
 */
uint32_t
apic_get_cpu_apic_id(int kernel_id)
{
    if ((unsigned int)kernel_id >= cpu_apic_count)
        return UINT32_MAX;

    return cpu_apic_ids[kernel_id];
}


/*
 * apic_get_cpu_kernel_id: returns the kernel_id of a cpu.
 * Receives as input the APIC ID of a CPU.
 */
int
apic_get_cpu_kernel_id(uint32_t apic_id)
{
    if (cpu_apic_count == 0)
        return 0;
    for (unsigned int cpu = 0; cpu < cpu_apic_count; cpu++)
        if (cpu_apic_ids[cpu] == apic_id)
            return cpu;
    return -1;
}

/* apic_get_lapic: returns a reference to the common memory address for Local APIC. */
volatile ApicLocalUnit*
apic_get_lapic(void)
{
    return lapic;
}

/*
 * apic_get_ioapic: returns the IOAPIC identified by its kernel ID.
 * Receives as input the IOAPIC's Kernel ID.
 * Returns a ioapic_data structure pointer with the IOAPIC's data.
 */
struct IoApicData *
apic_get_ioapic(int kernel_id)
{
    if ((unsigned int)kernel_id < apic_data.nioapics)
        return &apic_data.ioapic_list[kernel_id];
    return NULL;
}

/* apic_get_numcpus: returns the current number of cpus. */
uint8_t
apic_get_numcpus(void)
{
    return cpu_apic_count;
}

/* apic_get_num_ioapics: returns the current number of ioapics. */
uint8_t
apic_get_num_ioapics(void)
{
    return apic_data.nioapics;
}

int
apic_find_ioapic(uint32_t gsi, unsigned int *pin)
{
    for (unsigned int index = 0; index < apic_data.nioapics; index++) {
        const IoApicData *controller = &apic_data.ioapic_list[index];
        if (gsi >= controller->gsi_base && gsi - controller->gsi_base < controller->ngsis) {
            *pin = gsi - controller->gsi_base;
            return index;
        }
    }
    return -1;
}

/*
 * apic_get_current_cpu: returns the apic_id of current cpu.
 */
uint32_t
apic_get_current_cpu(void)
{
    if (lapic_x2_mode)
        return rdmsr(APIC_X2_MSR_ID);

    unsigned int eax, ebx, ecx, edx;
    eax = 1;
    ecx = 0;
    cpuid(eax, ebx, ecx, edx);
    return (ebx >> 24) & apic_id_mask;
}


void
lapic_init_mode(void)
{
    unsigned int eax = 1, ebx, ecx = 0, edx;
    uint64_t base = rdmsr(APIC_MSR);
    cpuid(eax, ebx, ecx, edx);
    if ((ecx & (1u << 21)) || (base & APIC_MSR_X2APIC)) {
        if (!(base & APIC_MSR_X2APIC))
            wrmsr(APIC_MSR, base | APIC_MSR_ENABLE | APIC_MSR_X2APIC);
        lapic_x2_mode = 1;
    }
}

uint32_t
lapic_read_register(unsigned int offset)
{
    if (lapic_x2_mode)
        return rdmsr(APIC_X2_MSR_BASE + (offset >> 4));
    return *(volatile uint32_t *)((volatile char *)lapic + offset);
}

void
lapic_write_register(unsigned int offset, uint32_t value)
{
    if (lapic_x2_mode)
        wrmsr(APIC_X2_MSR_BASE + (offset >> 4), value);
    else
        *(volatile uint32_t *)((volatile char *)lapic + offset) = value;
}

/*
 * apic_print_info: shows the list of Local APIC and IOAPIC.
 * Shows each CPU and IOAPIC, with Its Kernel ID and APIC ID.
 */
void apic_print_info(void)
{
    int i;
    int ncpus, nioapics;

    ncpus = apic_get_numcpus();
    nioapics = apic_get_num_ioapics();

    uint32_t lapic_id;
    uint16_t ioapic_id;

    IoApicData *ioapic;

    printf("CPUS:\n");
    for (i = 0; i < ncpus; i++) {
        lapic_id = apic_get_cpu_apic_id(i);
        if (lapic_x2_mode)
            printf(" CPU %d - APIC ID %x - x2APIC MSR\n", i, lapic_id);
        else
            printf(" CPU %d - APIC ID %x - addr=0x%p\n", i, lapic_id, apic_get_lapic());
    }

    printf("IOAPICS:\n");
    for (i = 0; i < nioapics; i++) {
        ioapic = apic_get_ioapic(i);
        if (!ioapic) {
            printf("ERROR: invalid IOAPIC ID %x\n", i);
        } else {
            ioapic_id = ioapic->apic_id;
            printf(" IOAPIC %d - APIC ID %x - addr=0x%p\n", i, ioapic_id, ioapic->ioapic);
        }
    }
}

void apic_send_ipi(unsigned dest_shorthand, unsigned deliv_mode, unsigned dest_mode, unsigned level, unsigned trig_mode, unsigned vector, unsigned dest_id)
{
    IcrLReg icrl_values;
    IcrHReg icrh_values;

    icrl_values.r = 0;
    icrh_values.r = 0;

    icrl_values.destination_shorthand = dest_shorthand;
    icrl_values.delivery_mode = deliv_mode;
    icrl_values.destination_mode = dest_mode;
    icrl_values.level = level;
    icrl_values.trigger_mode = trig_mode;
    icrl_values.vector = vector;
    icrh_values.destination_field = dest_id;

    if (lapic_x2_mode) {
        asm volatile("mfence; lfence" ::: "memory");
        wrmsr(APIC_X2_MSR_ICR, ((uint64_t)dest_id << 32) | icrl_values.r);
    } else {
        lapic->icr_high.r = icrh_values.r;
        lapic->icr_low.r = icrl_values.r;
    }
}

int
lapic_ipi_pending(void)
{
    return !lapic_x2_mode && lapic->icr_low.delivery_status == SEND_PENDING;
}

void
lapic_enable(void)
{
    lapic_write(spurious_vector, lapic_read(spurious_vector) | LAPIC_ENABLE);
}

void
lapic_disable(void)
{
    lapic_write(spurious_vector, lapic_read(spurious_vector) & ~LAPIC_ENABLE);
}

void
fix_apic_id_mask(void)
{
    if (lapic_x2_mode)
        return;

    if (lapic->version.r & APIC_VERSION_HAS_EXT_APIC_SPACE) {
        /* Extended registers beyond 0x3f0 are present */
        if (lapic->extended_feature.r & APIC_EXT_FEATURE_HAS_8BITID) {
            /* 8 bit APIC ids are supported on this local APIC */
            if (!(lapic->extended_control.r & APIC_EXT_CTRL_ENABLE_8BITID)) {
                printf("WARNING: Only 4 bit APIC ids\n");
                apic_id_mask = 0xf;
                return;
            }
        }
    }

    printf("8 bit APIC ids\n");
    apic_id_mask = 0xff;
}

void
lapic_setup(void)
{
    unsigned long flags;
    int cpu = cpu_number_slow();

    cpu_intr_save(&flags);

    lapic_write(lvt_lint0, lapic_read(lvt_lint0) | LAPIC_DISABLE);
    lapic_write(lvt_lint1, lapic_read(lvt_lint1) | LAPIC_DISABLE);
    if (((lapic_read(version) >> 16) & 0xff) >= 4)
        lapic_write(lvt_performance_monitor, lapic_read(lvt_performance_monitor) | LAPIC_DISABLE);
    if (cpu > 0)
      {
        lapic_write(lvt_timer, lapic_read(lvt_timer) | LAPIC_DISABLE);
      }
    lapic_write(task_pri, 0);

    /* Enable LAPIC to send or recieve IPI/SIPIs */
    lapic_write(spurious_vector, IOAPIC_SPURIOUS_BASE
                | ((lapic_read(version) & APIC_VERSION_HAS_DIRECTED_EOI)
                   ? LAPIC_ENABLE_DIRECTED_EOI : 0));

    lapic_write(error_status, 0);

    cpu_intr_restore(flags);
}

void
lapic_eoi(void)
{
    lapic_write(eoi, 0);
}

#define HPET32(x) *((volatile uint32_t *)((uint8_t *)hpet_addr + x))
#define HPET_CAP_PERIOD			0x04
#define HPET_CFG			0x10
# define HPET_CFG_ENABLE		(1 << 0)
# define HPET_LEGACY_ROUTE		(1 << 1)
#define HPET_COUNTER			0xf0
#define HPET_T0_CFG			0x100
# define HPET_T0_32BIT_MODE		(1 << 8)
# define HPET_T0_VAL_SET		(1 << 6)
# define HPET_T0_TYPE_PERIODIC		(1 << 3)
# define HPET_T0_INT_ENABLE		(1 << 2)
#define HPET_T0_COMPARATOR		0x108

#define FSEC_PER_NSEC			1000000
#define NSEC_PER_USEC			1000

/* This function sets up the HPET timer to be in
 * 32 bit periodic mode and not generating any interrupts.
 * The timer counts upwards and when it reaches 0xffffffff it
 * wraps to zero.  The timer ticks at a constant rate in nanoseconds which
 * is stored in hpet_period_nsec variable.
 */
void
hpet_init(void)
{
    uint32_t period;
    uint32_t val;

    if (hpet_addr == 0) {
        printf("HPET not available\n");
        return;
    }

    /* Find out how often the HPET ticks in nanoseconds */
    period = HPET32(HPET_CAP_PERIOD);
    hpet_period_nsec = period / FSEC_PER_NSEC;
    printf("HPET ticks every %d nanoseconds\n", hpet_period_nsec);

    /* Disable HPET and legacy interrupt routing mode */
    val = HPET32(HPET_CFG);
    val = val & ~(HPET_LEGACY_ROUTE | HPET_CFG_ENABLE);
    HPET32(HPET_CFG) = val;

    /* Clear the counter */
    HPET32(HPET_COUNTER) = 0;

    /* Set up 32 bit periodic timer with no interrupts */
    val = HPET32(HPET_T0_CFG);
    val = (val & ~HPET_T0_INT_ENABLE) | HPET_T0_32BIT_MODE | HPET_T0_TYPE_PERIODIC | HPET_T0_VAL_SET;
    HPET32(HPET_T0_CFG) = val;

    /* Set comparator to max */
    HPET32(HPET_T0_COMPARATOR) = 0xffffffff;

    /* Enable the HPET */
    HPET32(HPET_CFG) |= HPET_CFG_ENABLE;

    printf("HPET enabled\n");
}

void
hpet_udelay(uint32_t us)
{
    uint32_t start, now;
    uint32_t max_delay_us = 0xffffffff / NSEC_PER_USEC;

    if (us > max_delay_us) {
        printf("HPET ERROR: Delay too long, %d usec, truncating to %d usec\n",
               us, max_delay_us);
        us = max_delay_us;
    }

    /* Convert us to HPET ticks */
    us = (us * NSEC_PER_USEC) / hpet_period_nsec;

    start = HPET32(HPET_COUNTER);
    do {
        now = HPET32(HPET_COUNTER);
    } while (now - start < us);
}

void
hpet_mdelay(uint32_t ms)
{
    hpet_udelay(ms * 1000);
}

/* This function is called in clock_interrupt(), so it's possible to be called
   when HPET is not available.  */
uint32_t
hpclock_read_counter(void)
{
#ifdef APIC
    if (hpet_addr)
        return HPET32(HPET_COUNTER);
#endif
    return 0;
}

uint64_t
hpclock_ticks_to_nsec(uint32_t ticks)
{
    return (uint64_t) ticks * hpet_period_nsec;
}
