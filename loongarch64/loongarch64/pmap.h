/*
 * Copyright (c) 2023-2026 Free Software Foundation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef _LOONGARCH64_PMAP_H_
#define _LOONGARCH64_PMAP_H_

#ifndef __ASSEMBLER__

#include <kern/lock.h>
#include <mach/boolean.h>
#include <mach/kern_return.h>
#include <mach/machine/vm_param.h>
#include <mach/vm_prot.h>
#include <mach/vm_statistics.h>

typedef phys_addr_t pt_entry_t;

#define PT_ENTRY_NULL	((pt_entry_t *) 0)

#define LOONGARCH_PT_LEVELS		3
#define LOONGARCH_VPN_BITS		9
#define LOONGARCH_PTE_SIZE		8
#define LOONGARCH_PT_ENTRIES	512

#define LOONGARCH_VPN2_SHIFT	30
#define LOONGARCH_VPN1_SHIFT	21
#define LOONGARCH_VPN0_SHIFT	12
#define LOONGARCH_VPN_MASK		0x1ff

/* Span of a level-1 superpage mapping: 2MiB.  */
#define LOONGARCH_L1_SPAN		((vm_size_t) 1 << LOONGARCH_VPN1_SHIFT)

/* Span of a level-2 gigapage mapping: 1GiB.  */
#define LOONGARCH_L2_SPAN		((vm_size_t) 1 << LOONGARCH_VPN2_SHIFT)

#define round_l1(x)	(((vm_offset_t)(x) + LOONGARCH_L1_SPAN - 1) \
			 & ~(LOONGARCH_L1_SPAN - 1))
#define trunc_l1(x)	((vm_offset_t)(x) & ~(LOONGARCH_L1_SPAN - 1))
#define round_l2(x)	(((vm_offset_t)(x) + LOONGARCH_L2_SPAN - 1) \
			 & ~(LOONGARCH_L2_SPAN - 1))
#define trunc_l2(x)	((vm_offset_t)(x) & ~(LOONGARCH_L2_SPAN - 1))

#define lin2vpn2(a)		(((a) >> LOONGARCH_VPN2_SHIFT) & LOONGARCH_VPN_MASK)
#define lin2vpn1(a)		(((a) >> LOONGARCH_VPN1_SHIFT) & LOONGARCH_VPN_MASK)
#define lin2vpn0(a)		(((a) >> LOONGARCH_VPN0_SHIFT) & LOONGARCH_VPN_MASK)

#define LOONGARCH_PTE_A          (1UL << 0)
#define LOONGARCH_PTE_D          (1UL << 1)
#define LOONGARCH_PTE_U          (3UL << 2)
#define LOONGARCH_PTE_CACHED     (1UL << 4)
#define LOONGARCH_PTE_V          (1UL << 7)
#define LOONGARCH_PTE_WIRED      (1UL << 8)
#define LOONGARCH_PTE_MANAGED    (1UL << 9)
#define LOONGARCH_PTE_R          (1UL << 55)
#define LOONGARCH_PTE_W          (1UL << 56)
#define LOONGARCH_PTE_X          (1UL << 57)
#define LOONGARCH_PTE_NR         (1UL << 61)
#define LOONGARCH_PTE_NX         (1UL << 62)
#define LOONGARCH_PTE_PA_MASK    0x0000fffffffff000UL

#define pa_to_pte(pa)           ((pt_entry_t)(pa) & LOONGARCH_PTE_PA_MASK)
#define pte_to_pa(pte)          ((pte) & LOONGARCH_PTE_PA_MASK)
#define LOONGARCH_PTE_IS_LEAF(pte) ((pte) & LOONGARCH_PTE_V)

struct pmap {
	pt_entry_t		*root_table;
	int			ref_count;
	struct pmap_statistics	stats;
};

typedef struct pmap *pmap_t;

#define PMAP_NULL	((pmap_t) 0)

extern pmap_t kernel_pmap;
extern vm_offset_t kernel_virtual_start;
extern vm_offset_t kernel_virtual_end;

#define PMAP_ACTIVATE_KERNEL(cpu)	((void) (cpu))
#define PMAP_DEACTIVATE_KERNEL(cpu)	((void) (cpu))
#define PMAP_ACTIVATE_USER(pmap, thread, cpu)			\
	pmap_activate((pmap), (thread), (cpu))
#define PMAP_DEACTIVATE_USER(pmap, thread, cpu)			\
	pmap_deactivate((pmap), (thread), (cpu))
#define PMAP_CONTEXT(pmap, thread)

#define pmap_kernel()			(kernel_pmap)
#define pmap_resident_count(pmap)	((pmap)->stats.resident_count)
#define pmap_phys_address(address)	((phys_addr_t) (address))
#define pmap_phys_to_frame(phys)	((phys_addr_t) (phys) >> PAGE_SHIFT)
#define pmap_copy(dst, src, dst_addr, len, src_addr)
#define pmap_attribute(pmap, addr, size, attr, value)		\
	(KERN_INVALID_ADDRESS)

struct dtb_node;
extern void pmap_discover_physical_memory(struct dtb_node *node);
extern void pmap_bootstrap(void);
extern boolean_t pmap_fault_fixup(pmap_t, vm_offset_t, vm_prot_t);

extern void pmap_zero_page(phys_addr_t phys);
extern void pmap_copy_page(phys_addr_t src, phys_addr_t dst);
extern void copy_to_phys(vm_offset_t src, phys_addr_t dst, int count);
extern void copy_from_phys(phys_addr_t src, vm_offset_t dst, int count);
extern phys_addr_t kvtophys(vm_offset_t addr);

#endif /* __ASSEMBLER__ */

#endif /* _LOONGARCH64_PMAP_H_ */
