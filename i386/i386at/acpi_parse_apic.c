/* acpi_parse_apic.h - ACPI-MADT table parser. Source file
   Copyright (C) 2018-2020 Free Software Foundation, Inc.
   Written by Juan Bosco Garcia and Almudena Garcia Jurado-Centurion

   This file is part of Min_SMP.

   Min_SMP is free software; you can redistribute it and/or modify it
   under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   Min_SMP is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA. */

#include <string.h>         /* memcmp, memcpy... */

#include <stdint.h> /* uint16_t, uint32_t... */

#include <mach/machine.h>   /* machine_slot */
#include <mach/machine/multiboot2.h>

#include <kern/host.h>

#include <kern/printf.h>    /* printf */
#include <kern/debug.h>
#include <i386/vm_param.h>  /* phystokv */
#include <i386/apic.h>      /* lapic, ioapic... */
#include <i386/proc_reg.h>
#include <i386at/acpi_parse_apic.h>
#include <intel/pmap.h>
#include <vm/vm_kern.h>

#define ACPI_BOOT_TABLE_MAX_SIZE (1024 * 1024)

static uint64_t acpi_phys_limit;
static uint64_t dmar_address;
static boolean_t dmar_duplicate;
uint32_t *hpet_addr;

const char *
acpi_error_string(int err)
{
    switch (err) {
    case ACPI_BAD_CHECKSUM:  return "bad ACPI table checksum";
    case ACPI_BAD_ALIGN:     return "bad ACPI RSDP alignment";
    case ACPI_NO_RSDP:       return "no ACPI RSDP found";
    case ACPI_NO_RSDT:       return "no ACPI RSDT/XSDT found";
    case ACPI_BAD_SIGNATURE: return "bad ACPI table signature";
    case ACPI_NO_APIC:       return "no APIC/MADT table found";
    case ACPI_NO_LAPIC:      return "cannot map the Local APIC";
    case ACPI_APIC_FAILURE:  return "no usable APIC CPU topology";
    case ACPI_FIT_FAILURE:   return "cannot size the accepted CPU list";
    case ACPI_BAD_LENGTH:    return "invalid ACPI table length";
    case ACPI_BAD_ADDRESS:   return "invalid ACPI physical address";
    default:                 return "unknown ACPI/APIC error";
    }
}

/* Retains a copy of the detected and validated system RSDP. */
static struct acpi_rsdp2 acpi_rsdp_store;

/* This is NULL in the case where the RSDP cannot be found. */
static const struct acpi_rsdp2 *acpi_rsdp_verified = NULL;

/*
 * acpi_checksum: calculates the checksum of an ACPI table.
 * Receives as input the virtual address of the table.
 *
 * Returns 0 if success, other value if error.
 */
static uint8_t
acpi_checksum(const void *addr, uint32_t length)
{
    const uint8_t *bytes = addr;
    uint8_t checksum = 0;
    unsigned int i;

    /* Sum all bytes of addr */
    for (i = 0; i < length; i++)
        checksum += bytes[i];

    return checksum;
}

/*
 * acpi_check_signature: check if a signature match with the signature of its table.
 *
 * Receive as parameter both signatures: table signature, the signature which needs to check,
 * and real signature, the genuine signature of the table.
 *
 * Return 0 if success, other if error.
 */

static int
acpi_check_signature(const uint8_t table_signature[], const char *real_signature, uint8_t length)
{
    return memcmp(table_signature, real_signature, length);
}


/*
 * acpi_check_rsdp:
 * check if the RSDP "candidate" table is the real RSDP table.
 *
 * Compare the table signature with the ACPI signature for this table
 * and check is the checksum is correct.
 *
 * Receives as input the reference of RSDT table.
 *
 * Preconditions: RSDP pointer must not be NULL.
 *
 * Returns 1 if ACPI 1.0
 * Returns 2 if ACPI >= 2.0
 */
static int8_t
acpi_check_rsdp(const struct acpi_rsdp2 *rsdp)
{
    int is_rsdp;
    uint8_t cksum;

    /* Check if rsdp signature match with the ACPI RSDP signature. */
    is_rsdp = acpi_check_signature(rsdp->v1.signature, ACPI_RSDP_SIG, 8*sizeof(uint8_t));

    if (is_rsdp != ACPI_SUCCESS)
        return ACPI_BAD_SIGNATURE;

    if (rsdp->v1.revision == 0) {
        // ACPI 1.0
        printf("ACPI v1.0\n");
        cksum = acpi_checksum((void *)(&rsdp->v1), sizeof(struct acpi_rsdp));

        if (cksum != 0)
            return ACPI_BAD_CHECKSUM;

        return 1;

    } else if (rsdp->v1.revision == 2) {
        // ACPI >= 2.0
        printf("ACPI >= v2.0\n");
        cksum = acpi_checksum((void *)rsdp, sizeof(struct acpi_rsdp2));

        if (cksum != 0)
            return ACPI_BAD_CHECKSUM;

        return 2;
    }

    return ACPI_NO_RSDP;
}

/*
 * acpi_check_rsdp_align: check if the RSDP address is aligned.
 * Preconditions: The address must not be NULL
 *
 * Returns ACPI_SUCCESS (0) if success, ACPI_BAD_ALIGN if error
 */

static int8_t
acpi_check_rsdp_align(void *addr)
{
    /* check alignment. */
    if ((uintptr_t)addr & (ACPI_RSDP_ALIGN-1))
        return ACPI_BAD_ALIGN;

    return ACPI_SUCCESS;
}

/*
 * acpi_search_rsdp: search the rsdp table in a memory range.
 *
 * Receives as input the initial virtual address, and the length
 * of memory range.
 *
 * Preconditions: The start address (addr) must be aligned.
 *
 * Returns the virtual address of rsdp structure if success, NULL if failure.
 */
static const struct acpi_rsdp2 *
acpi_search_rsdp(const void *addr, uint32_t length)
{
    const void *end;

    /* Search RSDP in memory space between addr and addr+length. */
    for (end = addr+length; addr < end; addr += ACPI_RSDP_ALIGN) {

        /* Check if the current memory block stores the RSDP. */
        if ((addr != NULL) && (acpi_check_rsdp(addr) > 0)) {
            return (const struct acpi_rsdp2 *)addr;
        }
    }

    return NULL;
}

/*
 * acpi_rsdp_from_bios: tries to find the RSDP table,
 * searching It in many memory ranges, as It's written in ACPI Specification.
 *
 * Returns the virtual pointer to the RSDP structure if success, NULL
 * if failure.
 */
static const struct acpi_rsdp2 *
acpi_rsdp_from_bios (void)
{
    uint16_t *start = 0;
    phys_addr_t base = 0;
    const struct acpi_rsdp2 *rsdp = NULL;

    /* EDBA start address. */
    start = (uint16_t*) phystokv(0x040e);
    base = phystokv((*start) << 4); /* address = paragraph number * 16 */

    /* check alignment. */
    if (acpi_check_rsdp_align((void *)base) == ACPI_BAD_ALIGN)
        return 0;
    rsdp = acpi_search_rsdp((void *)base, 1024);

    if (rsdp == NULL) {
        /* If RSDP isn't in EDBA, search in the BIOS read-only memory space between 0E0000h and 0FFFFFh */
        rsdp = acpi_search_rsdp((void *)phystokv(0xe0000), 0x100000 - 0x0e0000);
    }

    return rsdp;
}

/*
 * acpi_get_sdt_base:
 *
 * acpi_initialise() should be called before use.
 * Returns the reference to RSDP structure if success, 0 if failure.
 */
static uint64_t
acpi_get_sdt_base (int *is_64bit)
{
  uint64_t sdt_base = 0;

  if (acpi_rsdp_verified != NULL)
    {
      *is_64bit = (acpi_rsdp_verified->v1.revision == 2);
      sdt_base = (*is_64bit
		  ? acpi_rsdp_verified->xsdt_addr
		  : acpi_rsdp_verified->v1.rsdt_addr);
    }

  return sdt_base;
}

static uint64_t
acpi_get_phys_limit(void)
{
    uint32_t eax = 0x80000000, ebx, ecx = 0, edx;
    unsigned int bits = 36;
    uint64_t limit;

    cpuid(eax, ebx, ecx, edx);
    if (eax >= 0x80000008) {
        eax = 0x80000008;
        ecx = 0;
        cpuid(eax, ebx, ecx, edx);
        if ((eax & 0xff) >= 32 && (eax & 0xff) <= 52)
            bits = eax & 0xff;
    }

    limit = ((uint64_t)pa_to_pte(UINT64_MAX) | (PAGE_SIZE - 1));
    if (limit >= VM_PAGE_HIGHMEM_LIMIT)
        limit = VM_PAGE_HIGHMEM_LIMIT - 1;
    if (limit >= (UINT64_C(1) << bits))
        limit = (UINT64_C(1) << bits) - 1;
    return limit + 1;
}

static boolean_t
acpi_phys_range_valid(uint64_t address, vm_size_t length)
{
    return address != 0 && address < acpi_phys_limit
        && length <= acpi_phys_limit - address;
}

static int
acpi_copy_phys(uint64_t address, void *buffer, vm_size_t length)
{
    uint8_t *destination = buffer;

    if (!acpi_phys_range_valid(address, length))
        return ACPI_BAD_ADDRESS;

    while (length != 0) {
        vm_offset_t offset = address % PAGE_SIZE;
        vm_size_t count = PAGE_SIZE - offset;
        pmap_mapwindow_t *window;

        if (count > length)
            count = length;
        window = pmap_get_mapwindow(pa_to_pte((phys_addr_t)address)
                                   | INTEL_PTE_VALID | INTEL_PTE_NCACHE
                                   | INTEL_PTE_WTHRU);
        memcpy(destination, (const void *)(window->vaddr + offset), count);
        pmap_put_mapwindow(window);
        address += count;
        destination += count;
        length -= count;
    }
    return ACPI_SUCCESS;
}

static int
acpi_validate_table(uint64_t address, const struct acpi_dhdr *header,
                    vm_size_t minimum)
{
    uint8_t buffer[256];
    uint8_t checksum = 0;
    uint32_t length = header->length;

    if (length < minimum || length > ACPI_BOOT_TABLE_MAX_SIZE)
        return ACPI_BAD_LENGTH;
    if (!acpi_phys_range_valid(address, length))
        return ACPI_BAD_ADDRESS;

    for (uint32_t offset = 0; offset < length;) {
        uint32_t count = length - offset;
        int error;

        if (count > sizeof buffer)
            count = sizeof buffer;
        error = acpi_copy_phys(address + offset, buffer, count);
        if (error != ACPI_SUCCESS)
            return error;
        checksum += acpi_checksum(buffer, count);
        offset += count;
    }
    return checksum == 0 ? ACPI_SUCCESS : ACPI_BAD_CHECKSUM;
}

static void
acpi_setup_hpet(uint64_t address, const struct acpi_dhdr *header)
{
    struct acpi_hpet hpet;
    uint64_t register_base;

    if (hpet_addr != NULL
        || acpi_validate_table(address, header, sizeof hpet) != ACPI_SUCCESS
        || acpi_copy_phys(address, &hpet, sizeof hpet) != ACPI_SUCCESS)
        return;

    register_base = hpet.address.addr64;
    if (hpet.address.is_io == 0 && acpi_phys_range_valid(register_base, 1024))
        hpet_addr = kmem_map_aligned_table(register_base, 1024,
                                          VM_PROT_READ | VM_PROT_WRITE);
    if (hpet_addr != NULL)
        printf("HPET at physical address 0x%llx\n", (unsigned long long)register_base);
}

/*
 * acpi_add_lapic: add a new Local APIC to cpu_to_lapic array
 * and increase the number of cpus.
 *
 * Receives as input the Local APIC entry in MADT/APIC table.
 */
static void
acpi_apic_add_lapic(uint32_t apic_id, uint32_t flags)
{
    if (!(flags & ACPI_LAPIC_FLAG_ENABLED) || apic_id == UINT32_MAX)
        return;

    if (!lapic_x2_mode && apic_id > apic_id_mask) {
        printf("APIC: LAPIC ID %#x requires x2APIC mode\n", apic_id);
        return;
    }

    if (apic_add_cpu(apic_id) != 0)
        printf("APIC: ignoring LAPIC ID %#x: NCPUS=%d limit reached\n",
               apic_id, NCPUS);
}

/*
 * apic_add_ioapic: add a new IOAPIC to IOAPICS array
 * and increase the number of IOAPIC.
 *
 * Receives as input the IOAPIC entry in MADT/APIC table.
 */

static void
acpi_apic_add_ioapic(struct acpi_apic_ioapic *ioapic_entry)
{
    IoApicData io_apic;

    /* Fill IOAPIC structure with its main fields */
    io_apic.apic_id = ioapic_entry->apic_id;
    io_apic.addr = ioapic_entry->addr;
    io_apic.gsi_base = ioapic_entry->gsi_base;
    io_apic.ioapic = (ApicIoUnit *)kmem_map_aligned_table(ioapic_entry->addr,
                                                          sizeof(ApicIoUnit),
                                                          VM_PROT_READ | VM_PROT_WRITE);
    if (io_apic.ioapic == NULL)
        return;
    volatile ApicIoUnit *registers = io_apic.ioapic;
    registers->select.r = APIC_IO_VERSION;
    io_apic.ngsis = ((registers->window.r >> APIC_IO_ENTRIES_SHIFT) & 0xff) + 1;

    /* Insert IOAPIC in the list. */
    apic_add_ioapic(io_apic);
}


/*
 * apic_add_ioapic: add a new IOAPIC to IOAPICS list
 * and increase the number of IOAPIC.
 *
 * Receives as input the IOAPIC entry in MADT/APIC table.
 */

static void
acpi_apic_add_irq_override(struct acpi_apic_irq_override* irq_override)
{
    IrqOverrideData irq_over;

    /* Fills IRQ override structure with its fields */
    irq_over.bus = irq_override->bus;
    irq_over.irq = irq_override->irq;
    irq_over.gsi = irq_override->gsi;
    irq_over.flags = irq_override->flags;

    /* Insert IRQ override in the list */
    apic_add_irq_override(irq_over);
}


/*
 * apic_parse_table: parse the MADT/APIC table.
 *
 * Read the APIC/MADT table entry to entry,
 * registering the APIC structures (Local APIC, IOAPIC or IRQ override) entries in their lists.
 */

static int
acpi_apic_parse_table(uint64_t address, uint32_t length,
                      uint64_t *lapic_address)
{
    boolean_t override_seen = FALSE;

    for (uint32_t offset = sizeof(struct acpi_apic); offset < length;) {
        uint64_t entry_address = address + offset;
        struct acpi_apic_dhdr header;
        union {
            struct acpi_apic_lapic lapic;
            struct acpi_apic_x2apic x2apic;
            struct acpi_apic_ioapic ioapic;
            struct acpi_apic_irq_override override;
            struct acpi_apic_lapic_addr_override lapic_override;
        } entry;
        uint32_t size;
        int error;

        if (length - offset < sizeof header)
            return ACPI_BAD_LENGTH;
        error = acpi_copy_phys(entry_address, &header, sizeof header);
        if (error != ACPI_SUCCESS)
            return error;
        if (header.length < sizeof header || header.length > length - offset)
            return ACPI_BAD_LENGTH;

        if (lapic_address != NULL) {
            size = header.type == ACPI_APIC_ENTRY_LAPIC_ADDR_OVERRIDE
                ? sizeof entry.lapic_override : 0;
        } else {
            switch (header.type) {
            case ACPI_APIC_ENTRY_LAPIC: size = sizeof entry.lapic; break;
            case ACPI_APIC_ENTRY_IOAPIC: size = sizeof entry.ioapic; break;
            case ACPI_APIC_ENTRY_IRQ_OVERRIDE: size = sizeof entry.override; break;
            case ACPI_APIC_ENTRY_X2APIC: size = sizeof entry.x2apic; break;
            default: size = 0; break;
            }
        }
        if (size > header.length)
            return ACPI_BAD_LENGTH;
        offset += header.length;
        if (size == 0)
            continue;
        error = acpi_copy_phys(entry_address, &entry, size);
        if (error != ACPI_SUCCESS)
            return error;

        switch (header.type) {
        case ACPI_APIC_ENTRY_LAPIC_ADDR_OVERRIDE:
            if (override_seen || size != header.length)
                return ACPI_BAD_LENGTH;
            override_seen = TRUE;
            *lapic_address = entry.lapic_override.address;
            break;
        case ACPI_APIC_ENTRY_LAPIC:
            if (entry.lapic.apic_id != UINT8_MAX)
                acpi_apic_add_lapic(entry.lapic.apic_id
                                    & (lapic_x2_mode ? UINT8_MAX : apic_id_mask),
                                    entry.lapic.flags);
            break;
        case ACPI_APIC_ENTRY_IOAPIC:
            acpi_apic_add_ioapic(&entry.ioapic);
            break;
        case ACPI_APIC_ENTRY_IRQ_OVERRIDE:
            acpi_apic_add_irq_override(&entry.override);
            break;
        case ACPI_APIC_ENTRY_X2APIC:
            acpi_apic_add_lapic(entry.x2apic.apic_id, entry.x2apic.flags);
            break;
        }
    }

    return ACPI_SUCCESS;
}


/*
 * acpi_apic_setup: parses the APIC/MADT table, to find the Local APIC and IOAPIC structures
 * and the common address for Local APIC.
 *
 * Receives as input a reference for APIC/MADT table.
 * Returns 0 if success.
 *
 * Fills the cpu_to_lapic and ioapics array, indexed by Kernel ID
 * with a relationship between Kernel ID and APIC ID,
 * and map the Local APIC common address, to fill the lapic reference.
 *
 * Precondition: The APIC pointer must not be NULL
 */

static int
acpi_apic_setup(uint64_t address, const struct acpi_apic *apic)
{
    uint64_t lapic_address = apic->lapic_addr;
    uint8_t ncpus, nioapics;
    int error;

    error = acpi_apic_parse_table(address, apic->header.length, &lapic_address);
    if (error != ACPI_SUCCESS)
        return error;

    lapic_init_mode();
    if (!lapic_x2_mode) {
        ApicLocalUnit *lapic_unit;

        if (lapic_address % PAGE_SIZE != 0
            || !acpi_phys_range_valid(lapic_address, sizeof *lapic_unit))
            return ACPI_BAD_ADDRESS;
        lapic_unit = kmem_map_aligned_table(lapic_address, sizeof *lapic_unit,
                                           VM_PROT_READ | VM_PROT_WRITE);
        if (lapic_unit == NULL)
            return ACPI_NO_LAPIC;
        apic_lapic_init(lapic_unit);
    }

    fix_apic_id_mask();

    if (apic_add_cpu(apic_get_current_cpu()) != 0)
        return ACPI_APIC_FAILURE;

    error = acpi_apic_parse_table(address, apic->header.length, NULL);
    if (error != ACPI_SUCCESS)
        return error;

    ncpus = apic_get_numcpus();
    nioapics = apic_get_num_ioapics();

    if (ncpus == 0 || nioapics == 0 || ncpus > NCPUS)
        return ACPI_APIC_FAILURE;

    return ACPI_SUCCESS;
}

/*
 * acpi_apic_init: find the MADT/APIC table in ACPI tables
 * and parses It to find Local APIC and IOAPIC structures.
 * Each Local APIC stores the info and control structores for a cpu.
 * The IOAPIC controls the communication of the processors with the I/O devices.
 *
 * Returns 0 if success, -1 if error.
 */
int
acpi_apic_init(void)
{
    uint64_t root_address, madt_address = 0;
    struct acpi_dhdr root, header;
    struct acpi_apic madt;
    size_t entry_size;
    uint32_t root_length;
    int is_64bit = 0;
    int error, madt_error = ACPI_NO_APIC;

    root_address = acpi_get_sdt_base(&is_64bit);
    if (root_address == 0)
        return ACPI_NO_RSDP;

    acpi_phys_limit = acpi_get_phys_limit();
    error = acpi_copy_phys(root_address, &root, sizeof root);
    if (error != ACPI_SUCCESS)
        return error;
    if (acpi_check_signature(root.signature,
                             is_64bit ? ACPI_XSDT_SIG : ACPI_RSDT_SIG, 4))
        return ACPI_BAD_SIGNATURE;

    entry_size = is_64bit ? sizeof(uint64_t) : sizeof(uint32_t);
    root_length = root.length;
    if (root_length < sizeof root || (root_length - sizeof root) % entry_size)
        return ACPI_BAD_LENGTH;
    error = acpi_validate_table(root_address, &root, sizeof root);
    if (error != ACPI_SUCCESS)
        return error;

    for (uint32_t offset = sizeof root; offset < root_length; offset += entry_size) {
        uint64_t address = 0;

        error = acpi_copy_phys(root_address + offset, &address, entry_size);
        if (error != ACPI_SUCCESS)
            return error;
        if (acpi_copy_phys(address, &header, sizeof header) != ACPI_SUCCESS)
            continue;
        if (acpi_check_signature(header.signature, ACPI_APIC_SIG, 4) == 0
            && madt_address == 0) {
            madt_error = acpi_validate_table(address, &header, sizeof madt);
            if (madt_error == ACPI_SUCCESS)
                madt_address = address;
        }
        if (acpi_check_signature(header.signature, "DMAR", 4) == 0) {
            if (dmar_address != 0)
                dmar_duplicate = TRUE;
            else
                dmar_address = address;
        }
        if (acpi_check_signature(header.signature, ACPI_HPET_SIG, 4) == 0)
            acpi_setup_hpet(address, &header);
    }

    printf("ACPI: %s at physical address 0x%llx (n = %u)\n",
           is_64bit ? ACPI_XSDT_SIG : ACPI_RSDT_SIG,
           (unsigned long long)root_address,
           (unsigned int)((root_length - sizeof root) / entry_size));
    if (madt_address == 0)
        return madt_error;
    error = acpi_copy_phys(madt_address, &madt, sizeof madt);
    if (error != ACPI_SUCCESS)
        return error;

    error = acpi_apic_setup(madt_address, &madt);
    if (error != ACPI_SUCCESS)
        return error;

    apic_print_info();
    return ACPI_SUCCESS;
}

int
acpi_get_dmar_ioapics(struct acpi_dmar_ioapic *controllers,
                     unsigned int *address_bits)
{
    struct {
        struct acpi_dhdr header;
        uint8_t haw, flags, reserved[10];
    } __attribute__((packed)) table;
    unsigned int scope_mask = 0;
    unsigned int count = apic_get_num_ioapics();

    if (!dmar_address || dmar_duplicate)
        return ACPI_BAD_SIGNATURE;
    int error = acpi_copy_phys(dmar_address, &table, sizeof table);
    if (error != ACPI_SUCCESS)
        return error;
    error = acpi_validate_table(dmar_address, &table.header, sizeof table);
    if (error != ACPI_SUCCESS)
        return error;
    if (!(table.flags & 1) || (table.flags & 2) || table.haw < 31 || table.haw > 63)
        return ACPI_APIC_FAILURE;

    for (uint32_t offset = sizeof table; offset < table.header.length;) {
        struct {
            uint16_t type, length;
        } header;
        struct {
            uint8_t flags, reserved;
            uint16_t segment;
            uint64_t address;
        } __attribute__((packed)) unit;
        uint32_t remaining = table.header.length - offset;

        if (remaining < sizeof header
            || acpi_copy_phys(dmar_address + offset, &header, sizeof header) != ACPI_SUCCESS
            || header.length < sizeof header || header.length > remaining)
            return ACPI_BAD_LENGTH;
        uint64_t address = dmar_address + offset + sizeof header;
        offset += header.length;
        if (header.type != 0)
            continue;
        if (header.length < sizeof header + sizeof unit
            || acpi_copy_phys(address, &unit, sizeof unit) != ACPI_SUCCESS)
            return ACPI_APIC_FAILURE;

        remaining = header.length - sizeof header - sizeof unit;
        address += sizeof unit;
        while (remaining != 0) {
            struct {
                uint8_t type, length, reserved[2], id, bus;
            } scope;

            if (remaining < sizeof scope
                || acpi_copy_phys(address, &scope, sizeof scope) != ACPI_SUCCESS
                || scope.length < sizeof scope || scope.length > remaining)
                return ACPI_BAD_LENGTH;
            if (scope.type == 3) {
                uint8_t path[2];
                if (!unit.address || unit.address % PAGE_SIZE != 0
                    || !acpi_phys_range_valid(unit.address, PAGE_SIZE)
                    || scope.length != sizeof scope + sizeof path
                    || acpi_copy_phys(address + sizeof scope, path, sizeof path) != ACPI_SUCCESS
                    || path[0] > 31 || path[1] > 7)
                    return ACPI_APIC_FAILURE;
                unsigned int controller;
                for (controller = 0; controller < count; controller++)
                    if (apic_get_ioapic(controller)->apic_id == scope.id)
                        break;
                if (controller == count || (scope_mask & (1u << controller)))
                    return ACPI_APIC_FAILURE;
                scope_mask |= 1u << controller;
                controllers[controller] = (struct acpi_dmar_ioapic){
                    .registers = unit.address,
                    .source_id = (scope.bus << 8) | (path[0] << 3) | path[1],
                };
            }
            remaining -= scope.length;
            address += scope.length;
        }
    }
    *address_bits = table.haw + 1;
    return count && scope_mask == (1u << count) - 1 ? ACPI_SUCCESS : ACPI_APIC_FAILURE;
}

static const struct acpi_rsdp2 *
acpi_mb2_initialise (const struct multiboot2_raw_info *bi)
{
  const struct acpi_rsdp2 *rsdp = NULL;

  assert (bi != NULL);
  if (bi->total_size < offsetof (struct multiboot2_raw_info, content))
    return NULL;

  uint32_t tags_len = bi->total_size
    - offsetof (struct multiboot2_raw_info, content);
  uint32_t offset = 0;

  while (tags_len - offset >= sizeof (struct multiboot2_tag))
    {
      const struct multiboot2_tag *tag =
	(const struct multiboot2_tag *)(&bi->content[offset]);

      if (tag->size < sizeof (*tag) || tag->size > tags_len - offset)
	break;

      switch (tag->type)
	{
	case MULTIBOOT2_TAG_TYPE_ACPI_OLD:
	  {
	    if (rsdp == NULL)
	      {
		const struct multiboot2_tag_old_acpi *old_acpi =
		  (const struct multiboot2_tag_old_acpi *)tag;

		if (old_acpi->size >= offsetof (typeof (*old_acpi), rsdp)
		    + sizeof (struct acpi_rsdp))
		  rsdp = (const struct acpi_rsdp2 *)old_acpi->rsdp;
	      }
	  }
	  break;

	case MULTIBOOT2_TAG_TYPE_ACPI_NEW:
	  {
	    const struct multiboot2_tag_new_acpi *new_acpi =
	      (const struct multiboot2_tag_new_acpi *)tag;

	    if (new_acpi->size >= offsetof (typeof (*new_acpi), rsdp)
		+ sizeof (struct acpi_rsdp2))
	      rsdp = (const struct acpi_rsdp2 *)new_acpi->rsdp;
	  }
	  break;

	case MULTIBOOT2_TAG_TYPE_EFI64:
	  if (tag->size >= sizeof (struct multiboot2_tag_efi64))
	    host_efi_systab = ((const struct multiboot2_tag_efi64 *)tag)->pointer;
	  break;
	case MULTIBOOT2_TAG_TYPE_EFI32:
	  if (tag->size >= sizeof (struct multiboot2_tag_efi32))
	    host_efi_systab32 = ((const struct multiboot2_tag_efi32 *)tag)->pointer;
	  break;
	default:
	  break;
	}

      uint32_t next = MULTIBOOT2_NEXT_TAG_OFFSET (tag->size);
      if (next < tag->size || next > tags_len - offset)
	break;
      offset += next;
    }

  if (rsdp != NULL && acpi_check_rsdp (rsdp) <= 0)
    rsdp = NULL;

  return rsdp;
}

void
acpi_initialise (const struct multiboot2_raw_info *bi)
{
  const struct acpi_rsdp2 *rsdp = NULL;

  if (bi != NULL)
    rsdp = acpi_mb2_initialise (bi);

  if (rsdp == NULL)
    rsdp = acpi_rsdp_from_bios ();

  if (rsdp != NULL)
    {
      memcpy (&acpi_rsdp_store,
	      rsdp,
	      rsdp->v1.revision == 2
	      ? sizeof (struct acpi_rsdp2)
	      : sizeof (struct acpi_rsdp));

      acpi_rsdp_verified = &acpi_rsdp_store;
    }
  else
    acpi_rsdp_verified = NULL;
}
