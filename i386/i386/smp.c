/* smp.h - i386 SMP controller for Mach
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

#include <string.h>
#include <i386/apic.h>
#include <i386/smp.h>
#include <i386/cpu.h>
#include <i386/pio.h>
#include <i386/pit.h>
#include <i386/vm_param.h>
#include <i386at/idt.h>
#include <i386at/cram.h>
#include <i386at/acpi_parse_apic.h>
#include <kern/debug.h>
#include <kern/printf.h>
#include <mach/machine.h>

#include <kern/smp.h>

/*
 * smp_data_init: initialize smp_data structure
 * Must be called after smp_init(), once all APIC structures
 * has been initialized
 */
static void smp_data_init(void)
{
    uint8_t numcpus = apic_get_numcpus();
    smp_set_numcpus(numcpus);

    for(int i = 0; i < numcpus; i++){
            machine_slot[i].is_cpu = TRUE;
    }

}

static void smp_send_ipi(unsigned cpu, unsigned vector)
{
    unsigned long flags;
    uint32_t apic_id = apic_get_cpu_apic_id(cpu);

    cpu_intr_save(&flags);

    do {
        cpu_pause();
    } while (lapic_ipi_pending());

    apic_send_ipi(NO_SHORTHAND, FIXED, PHYSICAL, ASSERT, EDGE, vector, apic_id);

    cpu_intr_restore(flags);
}

void smp_remote_ast(unsigned cpu)
{
    smp_send_ipi(cpu, CALL_AST_CHECK);
}

void smp_pmap_update(unsigned cpu)
{
    smp_send_ipi(cpu, CALL_PMAP_UPDATE);
}

static void
wait_for_startup_ipi(uint32_t apic_id)
{
    unsigned int remaining = 10000;
    while (lapic_ipi_pending()) {
        if (remaining-- == 0)
            panic("SMP: startup IPI to APIC ID %#x timed out", apic_id);
        pit_udelay(10);
    }
}

static int
smp_send_ipi_init(uint32_t apic_id)
{
    int err;

    lapic_write(error_status, 0);
    err = lapic_read(error_status);

    /* Assert INIT IPI:
     *
     * This is EDGE triggered to match the deassert, and is targeted at one
     * AP by its APIC ID rather than broadcast.
     */
    apic_send_ipi(NO_SHORTHAND, INIT, PHYSICAL, ASSERT, EDGE, 0, apic_id);

    /* Wait for delivery */
    wait_for_startup_ipi(apic_id);

    /* Deassert INIT IPI:
     *
     * NB: This must be an EDGE triggered deassert signal.
     * A LEVEL triggered deassert is only supported on very old hardware
     * that does not support STARTUP IPIs at all, and instead jump
     * via a warm reset vector.
     */
    apic_send_ipi(NO_SHORTHAND, INIT, PHYSICAL, DE_ASSERT, EDGE, 0, apic_id);

    /* Wait for delivery */
    wait_for_startup_ipi(apic_id);

    err = lapic_read(error_status);
    if (err) {
        printf("ESR error upon INIT 0x%x\n", err);
    }
    return 0;
}

static int
smp_send_ipi_startup_twice(uint32_t apic_id, int vector)
{
    int i, accept_err, send_err;
    volatile int err;

    for (i = 0; i < 2; i++) {
        lapic_write(error_status, 0);
        err = lapic_read(error_status);
        /* Suppress unused variable warning for the necessary dummy read.*/
        (void) err;

        /* StartUp IPI:
         *
         * Have not seen any documentation for trigger mode for this IPI
         * but it seems to work with EDGE.  (AMD BKDG FAM16h document specifies dont care)
         */
        apic_send_ipi(NO_SHORTHAND, STARTUP, PHYSICAL, ASSERT, EDGE, vector, apic_id);

        pit_udelay(10);

        /* Wait for other cpu to accept IPI */
        wait_for_startup_ipi(apic_id);
        send_err = lapic_read(error_status);

        pit_udelay(10);

        lapic_write(error_status, 0);
        accept_err = lapic_read(error_status) & 0xef;

        if (send_err || accept_err)
            break;
    }

    if (send_err)
        printf("ESR error: DID NOT SEND? 0x%x\n", send_err);
    if (accept_err)
        printf("ESR error: delivery 0x%x\n", accept_err);

    return send_err | accept_err;
}

/* See Intel IA32/64 Software Developer's Manual 3A Section 8.4.4.1 */
int smp_startup_cpus(unsigned bsp_apic_id, phys_addr_t start_eip)
{
    int err;
    uint8_t ncpus;
    int cpu;
#if 0
    /* This block goes with a legacy method of INIT that only works with
     * old hardware that does not support SIPIs.
     * Must use INIT DEASSERT LEVEL triggered IPI to use this block.
     * (At least one AMD FCH does not support this IPI mode,
     * See AMD BKDG FAM16h document # 48751 page 461).
     */

    /* Tell CMOS to warm reset through through 40:67 */
    outb(CMOS_ADDR, CMOS_SHUTDOWN);
    outb(CMOS_DATA, CM_JMP_467);

    /* Set warm reset vector to point to AP startup code */
    uint16_t dword[2];
    dword[0] = 0;
    dword[1] = start_eip >> 4;
    memcpy((uint8_t *)phystokv(0x467), dword, 4);
#endif

    /* Local cache flush */
    asm("wbinvd":::"memory");

    printf("Sending IPIs from BSP APIC ID %u...\n", bsp_apic_id);

    /* Target each AP from the MADT individually.  The previous broadcast
     * "all excluding self" shorthand is rejected by some hypervisors
     * (bhyve) and is not the documented per-AP INIT/SIPI sequence. */
    ncpus = apic_get_numcpus();
    for (cpu = 0; cpu < ncpus; cpu++) {
        uint32_t apic_id = apic_get_cpu_apic_id(cpu);
        if (apic_id == UINT32_MAX || apic_id == bsp_apic_id)
            continue;
        smp_send_ipi_init(apic_id);
        err = smp_send_ipi_startup_twice(apic_id, start_eip >> STARTUP_VECTOR_SHIFT);
        if (err)
            panic("SMP: AP %d (APIC ID %#x) failed to start: ESR %#x",
                  cpu, apic_id, err);
    }
    printf("done\n");
    return 0;
}

/*
 * smp_init: initialize the SMP support, starting the cpus searching
 * and enumeration.
 */
int smp_init(void)
{
    smp_data_init();

    return 0;
}
