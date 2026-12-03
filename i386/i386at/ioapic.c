/*
 * Copyright (C) 2019 Free Software Foundation, Inc.
 *
 * This file is part of GNU Mach.
 *
 * GNU Mach is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * GNU Mach is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA.
 */

#include <sys/types.h>
#include <i386/ipl.h>
#include <machine/irq.h>
#include <i386/fpu.h>
#include <i386/hardclock.h>
#include <i386at/kd.h>
#include <i386at/idt.h>
#include <i386at/vtd_irq.h>
#include <i386/pio.h>
#include <i386/pit.h>
#include <i386/pic.h> /* only for macros */
#include <i386/proc_reg.h>
#include <i386/smp.h>
#include <mach/machine.h>
#include <kern/assert.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <kern/machine.h>
#include <kern/timer.h>
#include <kern/lock.h>
#include <device/irq_status.h>

static struct {
    uint8_t controller;
    uint8_t pin;
    boolean_t valid;
} irq_routes[NINTR];
static unsigned int next_irq_cpu = 1;
static uint32_t ioapic_destination_limit = UINT8_MAX;
static boolean_t ioapic_vtd_remap;
static boolean_t bsp_uses_local_timer;
int pic_mode = ACPI_PICMODE_APIC;

#define IOAPIC_REMAP_FORMAT (1u << 16)
#define IOAPIC_REMAP_INDEX_SHIFT 17

uint32_t lapic_timer_val = 0;
uint32_t calibrated_ticks = 0;

spl_t curr_ipl[NCPUS] = {0};
int spl_init = 0;

def_simple_lock_irq_data(static, ioapic_lock)	/* Lock for non-atomic window accesses to ioapic */

int iunit[NINTR];

interrupt_handler_fn ivect[NINTR] = {
    [0] = (interrupt_handler_fn)hardclock,
    [1] = kdintr,
    [2 ... 12] = intnull,
    [13] = fpintr,
    [14 ... NINTR - 1] = intnull,
};

struct irqinfo irqinfo[NINTR];

void
picdisable(void)
{
    int i;

    asm("cli");
    for (i = 0; i < NCPUS; i++)
        curr_ipl[i] = SPLHI;

    /*
    ** Disable PIC
    */
    outb ( PIC_SLAVE_OCW, PICS_MASK );
    outb ( PIC_MASTER_OCW, PICM_MASK );
}

void
intnull(int unit_dev)
{
    printf("intnull(%d)\n", unit_dev);
}

static uint32_t
ioapic_read(uint8_t id, uint8_t reg)
{
    volatile ApicIoUnit *ioapic = apic_get_ioapic(id)->ioapic;
    ioapic->select.r = reg;
    return ioapic->window.r;
}

static void
ioapic_write(uint8_t id, uint8_t reg, uint32_t value)
{
    volatile ApicIoUnit *ioapic = apic_get_ioapic(id)->ioapic;
    ioapic->select.r = reg;
    ioapic->window.r = value;
}

static void
ioapic_read_entry(int apic, int pin, struct ioapic_route_entry *e)
{
    union ioapic_route_entry_union entry;

    entry.lo = ioapic_read(apic, APIC_IO_REDIR_LOW(pin));
    entry.hi = ioapic_read(apic, APIC_IO_REDIR_HIGH(pin));

    *e = entry.both;
}

/* Write the high word first because mask bit is in low word */
static void
ioapic_write_entry(int apic, int pin, struct ioapic_route_entry e)
{
    union ioapic_route_entry_union entry = {{0, 0}};

    entry.both = e;
    ioapic_write(apic, APIC_IO_REDIR_HIGH(pin), entry.hi);
    ioapic_write(apic, APIC_IO_REDIR_LOW(pin), entry.lo);
}

/* When toggling the interrupt via mask, write low word only */
static void
ioapic_toggle_entry(int apic, int pin, int mask)
{
    union ioapic_route_entry_union entry;

    spl_t s = simple_lock_irq(&ioapic_lock);
    ioapic_read_entry(apic, pin, &entry.both);
    entry.both.mask = mask & 0x1;
    ioapic_write(apic, APIC_IO_REDIR_LOW(pin), entry.lo);
    simple_unlock_irq(s, &ioapic_lock);
}

static int
ioapic_version(int apic)
{
    return (ioapic_read(apic, APIC_IO_VERSION) >> APIC_IO_VERSION_SHIFT) & 0xff;
}

static void timer_expiry_callback(void *arg)
{
    volatile int *done = arg;
    *done = 1;
}

static uint32_t
timer_measure_10x_apic_hz(void)
{
    volatile int done = 0;
    uint32_t start = 0xffffffff;
    timeout_data_t tmp_timer;
    tmp_timer.fcn = timer_expiry_callback;
    tmp_timer.param = (void *)&done;
    tmp_timer.set = 0;

    printf("timer calibration...");

    /* Set APIC timer */
    lapic_write(init_count, start);

    /* Delay for 10 ticks (10 * 1/hz seconds) */
    set_timeout(&tmp_timer, 10);
    do {
        cpu_pause();
    } while (!done);

    /* Stop APIC timer */
    lapic_write(lvt_timer, lapic_read(lvt_timer) | LAPIC_DISABLE);

    printf(" done\n");

    return start - lapic_read(cur_count);
}

void
calibrate_lapic_timer(void)
{
    spl_t s;

    /* Set one-shot timer */
    lapic_write(divider_config, LAPIC_TIMER_DIVIDE_2);
    lapic_write(lvt_timer, IOAPIC_INT_BASE);

    /* Measure number of APIC timer ticks in 10 mach ticks
     * divide by 10 because we want to know how many in 1 tick */
    if (!calibrated_ticks) {
        if (bsp_uses_local_timer) {
            lapic_write(lvt_timer, IOAPIC_INT_BASE | LAPIC_DISABLE);
            lapic_write(init_count, UINT32_MAX);
            pit_mdelay(10);
            calibrated_ticks = (uint64_t)(UINT32_MAX - lapic_read(cur_count))
                               * 100 / hz;
            if (!calibrated_ticks)
                panic("LAPIC: timer calibration failed");
            return;
        }
        unmask_irq(0);
        s = splhigh();
        spl0();
        calibrated_ticks = timer_measure_10x_apic_hz() / 10;
        splx(s);
    }
}

void
lapic_enable_timer(void)
{
    /* Set up counter */
    lapic_write(init_count, calibrated_ticks);
    lapic_write(divider_config, LAPIC_TIMER_DIVIDE_2);

    /* Set the timer to interrupt periodically on remapped timer GSI */
    lapic_write(lvt_timer, IOAPIC_INT_BASE | LAPIC_TIMER_PERIODIC);

    /* Some buggy hardware requires this set again */
    lapic_write(divider_config, LAPIC_TIMER_DIVIDE_2);

    /* Enable interrupts for the first time */
    printf("LAPIC timer configured on cpu%d\n", cpu_number());
}

void
ioapic_toggle(int irq, int mask)
{
    if ((unsigned int)irq < NINTR && irq_routes[irq].valid)
        ioapic_toggle_entry(irq_routes[irq].controller, irq_routes[irq].pin, mask);
}

static boolean_t
ioapic_kvm_extended_destination(void)
{
    unsigned int eax = 1, ebx, ecx = 0, edx;

    if (!lapic_x2_mode)
        return FALSE;
    cpuid(eax, ebx, ecx, edx);
    if (!(ecx & (1u << 31)))
        return FALSE;

    for (unsigned int base = 0x40000000; base < 0x40010000; base += 0x100) {
        eax = base;
        ecx = 0;
        cpuid(eax, ebx, ecx, edx);
        if (ebx != 0x4b4d564b || ecx != 0x564b4d56 || edx != 0x0000004d
            || eax < base + 1)
            continue;

        eax = base + 1;
        ecx = 0;
        cpuid(eax, ebx, ecx, edx);
        return (eax & (1u << 15)) != 0;
    }
    return FALSE;
}

static void
ioapic_set_destination(struct ioapic_route_entry *entry, uint32_t destination)
{
    assert(destination < ioapic_destination_limit);
    entry->dest = destination & UINT8_MAX;
    entry->virt_dest = destination >> 8;
}

void
ioapic_route_user_irq(unsigned int irq)
{
    if (irq >= NINTR || !irq_routes[irq].valid)
        return;

    spl_t ipl = simple_lock_irq(&ioapic_lock);
    unsigned int count = apic_get_numcpus();
    for (unsigned int scanned = 0; scanned < count; scanned++) {
        unsigned int cpu = next_irq_cpu % count;
        next_irq_cpu = cpu + 1;
        uint32_t destination = apic_get_cpu_apic_id(cpu);

        if ((!ioapic_vtd_remap && destination >= ioapic_destination_limit)
            || !__atomic_load_n(&machine_slot[cpu].running, __ATOMIC_ACQUIRE))
            continue;

        struct ioapic_route_entry entry;
        unsigned int controller = irq_routes[irq].controller;
        unsigned int pin = irq_routes[irq].pin;
        ioapic_read_entry(controller, pin, &entry);
        assert(entry.mask == IOAPIC_MASK_DISABLED);
        if (ioapic_vtd_remap)
            vtd_irq_move(irq, destination);
        else {
            ioapic_set_destination(&entry, destination);
            ioapic_write_entry(controller, pin, entry);
        }
        break;
    }
    simple_unlock_irq(ipl, &ioapic_lock);
}

boolean_t
ioapic_bsp_uses_local_timer(void)
{
    return bsp_uses_local_timer;
}

void
ioapic_irq_eoi(int irq)
{
    union ioapic_route_entry_union oldentry, entry;

    lapic_eoi();
    if ((unsigned int)irq >= NINTR || !irq_routes[irq].valid
        || irqinfo[irq].trigger != IOAPIC_LEVEL_TRIGGERED
        || !(lapic_read(spurious_vector) & LAPIC_ENABLE_DIRECTED_EOI))
        return;

    int apic = irq_routes[irq].controller;
    int pin = irq_routes[irq].pin;
    spl_t s = simple_lock_irq(&ioapic_lock);

    if (ioapic_version(apic) < 0x20) {
        /* Workaround for old IOAPICs with no specific EOI */

        /* Mask the pin and change to edge triggered */
        ioapic_read_entry(apic, pin, &entry.both);
        oldentry = entry;
        entry.both.mask = IOAPIC_MASK_DISABLED;
        entry.both.trigger = IOAPIC_EDGE_TRIGGERED;
        ioapic_write_entry(apic, pin, entry.both);

        /* Restore level entry */
        ioapic_write_entry(apic, pin, oldentry.both);
    } else {
        volatile ApicIoUnit *ioapic = apic_get_ioapic(apic)->ioapic;
        ioapic->eoi.r = irqinfo[irq].vector;
    }

    simple_unlock_irq(s, &ioapic_lock);

}

static unsigned int
override_irq(IrqOverrideData *override, union ioapic_route_entry_union *entry)
{
    entry->both.trigger = (override->flags & APIC_IRQ_OVERRIDE_TRIGGER_MASK)
                          == APIC_IRQ_OVERRIDE_LEVEL_TRIGGERED
                          ? IOAPIC_LEVEL_TRIGGERED : IOAPIC_EDGE_TRIGGERED;
    entry->both.polarity = (override->flags & APIC_IRQ_OVERRIDE_POLARITY_MASK)
                           == APIC_IRQ_OVERRIDE_ACTIVE_LOW
                           ? IOAPIC_ACTIVE_LOW : IOAPIC_ACTIVE_HIGH;
    printf("IRQ override: pin=%d gsi=%d trigger=%s polarity=%s\n",
           override->irq, override->gsi,
           entry->both.trigger == IOAPIC_LEVEL_TRIGGERED ? "LEVEL" : "EDGE",
           entry->both.polarity == IOAPIC_ACTIVE_LOW ? "LOW" : "HIGH");

    return override->gsi;
}

void
ioapic_configure(uint32_t bsp_apic_id)
{
    ioapic_vtd_remap = vtd_irq_requested();
    if (!ioapic_vtd_remap && ioapic_kvm_extended_destination()) {
        ioapic_destination_limit = 1u << 15;
        printf("IOAPIC: KVM extended destinations enabled\n");
    }

    uint32_t destination = bsp_apic_id;
    if (!ioapic_vtd_remap && destination >= ioapic_destination_limit) {
        for (unsigned int cpu = 1; cpu < apic_get_numcpus(); cpu++) {
            destination = apic_get_cpu_apic_id(cpu);
            if (destination < ioapic_destination_limit)
                break;
        }
        if (destination < ioapic_destination_limit)
            bsp_uses_local_timer = TRUE;
        else {
            printf("IOAPIC: no direct destination; using interrupt remapping\n");
            ioapic_vtd_remap = TRUE;
            destination = bsp_apic_id;
        }
    }
    if (ioapic_vtd_remap)
        vtd_irq_prepare();

    lapic_write(spurious_vector, IOAPIC_SPURIOUS_BASE);
    union ioapic_route_entry_union entry = {{0, 0}};

    entry.both.delvmode = IOAPIC_FIXED;
    entry.both.destmode = IOAPIC_PHYSICAL;
    entry.both.mask = IOAPIC_MASK_DISABLED;
    if (!ioapic_vtd_remap)
        ioapic_set_destination(&entry.both, destination);

    for (int apic = 0; apic < apic_get_num_ioapics(); apic++) {
        const IoApicData *controller = apic_get_ioapic(apic);
        if (ioapic_vtd_remap && ioapic_version(apic) < 0x20)
            panic("VT-d: I/O APIC %d has no directed EOI register", apic);
        for (unsigned int pin = 0; pin < controller->ngsis; pin++) {
            uint8_t reg = APIC_IO_REDIR_LOW(pin);
            ioapic_write(apic, reg, ioapic_read(apic, reg) | (1u << 16));
        }
        printf("IOAPIC %d version %#x, GSI %u-%u\n", apic, ioapic_version(apic),
               controller->gsi_base, controller->gsi_base + controller->ngsis - 1);
    }

    for (unsigned int pass = 0; pass < 2; pass++) {
        for (unsigned int irq = 0; irq < NINTR; irq++) {
            IrqOverrideData *override = acpi_get_irq_override(irq);
            if ((override != NULL) != (pass == 0))
                continue;

            entry.both.trigger = irq < 16 ? IOAPIC_EDGE_TRIGGERED : IOAPIC_LEVEL_TRIGGERED;
            entry.both.polarity = irq < 16 ? IOAPIC_ACTIVE_HIGH : IOAPIC_ACTIVE_LOW;
            uint32_t gsi = override ? override_irq(override, &entry) : irq;
            if (!override) {
                boolean_t claimed = FALSE;
                for (unsigned int source = 0; source < 16; source++) {
                    const IrqOverrideData *other = acpi_get_irq_override(source);
                    if (other && irq_routes[source].valid && other->gsi == gsi)
                        claimed = TRUE;
                }
                if (claimed)
                    continue;
            }

            unsigned int pin;
            int apic = apic_find_ioapic(gsi, &pin);
            if (apic < 0)
                continue;

            entry.both.vector = IOAPIC_INT_BASE + irq;
            if (ioapic_vtd_remap) {
                entry.hi = IOAPIC_REMAP_FORMAT | (irq << IOAPIC_REMAP_INDEX_SHIFT);
                vtd_irq_add(irq, apic, entry.both.vector, entry.both.trigger, destination);
            }
            ioapic_write_entry(apic, pin, entry.both);
            irq_routes[irq].controller = apic;
            irq_routes[irq].pin = pin;
            irq_routes[irq].valid = TRUE;
            irqinfo[irq].vector = entry.both.vector;
            irqinfo[irq].trigger = entry.both.trigger;
        }
    }
    if (!bsp_uses_local_timer && !irq_routes[0].valid)
        panic("IOAPIC: missing PIT route for IRQ 0");
    if (ioapic_vtd_remap)
        vtd_irq_enable();

    /* Start the IO APIC receiving interrupts */
    lapic_setup();
    lapic_enable();
}
