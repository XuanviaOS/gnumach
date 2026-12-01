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

#include <string.h>
#include <device/dtb.h>
#include <kern/bootstrap.h>
#include <kern/debug.h>
#include <kern/slab.h>
#include <riscv64/model_dep.h>
#include <riscv64/spl.h>
#include <mach/vm_prot.h>
#include <riscv64/proc_reg.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_page.h>

typedef void (*pmap_leaf_fn)(vm_offset_t va, pt_entry_t *pte,
                             void *arg);

static struct pmap kernel_pmap_store;
pmap_t kernel_pmap;
decl_simple_lock_data(static,pmap_lock);

#if NCPUS > 1
unsigned long riscv_secondary_satp;
#endif

vm_offset_t kernel_virtual_start;
vm_offset_t kernel_virtual_end;
vm_offset_t kernel_phys_start;
vm_offset_t kernel_phys_end;

/* Largest usable RAM region reported by the device tree.  */
static phys_addr_t phys_mem_start;
static vm_size_t phys_mem_size;

extern const void __text_start;
extern const void _end;

static vm_offset_t heap_start;
static vm_offset_t heap_end;

#define RISCV_PTE_WIRED (1UL << 8)
#define RISCV_PTE_MANAGED (1UL << 9)
#define RISCV_PTE_ACCESS (RISCV_PTE_R | RISCV_PTE_W | RISCV_PTE_X)
#define RISCV_PTE_HISTORY (RISCV_PTE_A | RISCV_PTE_D)

struct pv_entry {
	pt_entry_t *pte;
	pmap_t pmap;
	struct pv_entry *next;
};

struct pv_head {
	struct pv_entry first;
	pt_entry_t history;
};

static struct pv_head *pv_heads;
static struct kmem_cache pv_cache, pmap_cache;

static void
pmap_exclude_from_bootstrap_heap(phys_addr_t start, phys_addr_t end)
{
	phys_addr_t lower_end, upper_start;
	vm_size_t lower_size, upper_size;

	if (end <= heap_start || start >= heap_end)
		return;

	lower_end = trunc_page(start);
	upper_start = round_page(end);
	lower_size = lower_end > heap_start ? lower_end - heap_start : 0;
	upper_size = heap_end > upper_start ? heap_end - upper_start : 0;

	if (lower_size >= upper_size)
		heap_end = lower_end;
	else
		heap_start = upper_start;

	if (heap_start >= heap_end)
		panic("pmap: no physical memory available for bootstrap");
}

typedef enum {
	NO_CREATE,
	BOOT_ALLOC,
	PAGE_GRAB
} pmap_create_flag_t;

static spl_t
pmap_lock_acquire(void)
{
	spl_t spl = splvm();

	simple_lock(&pmap_lock);
	return spl;
}

static void
pmap_lock_release(spl_t spl)
{
	simple_unlock(&pmap_lock);
	splx(spl);
}

static void
pmap_flush(void)
{
	sfence_vma();
#if NCPUS > 1
	riscv_remote_tlb_flush(0, 0);
#endif
}

static void
pmap_create_table_and_link(pmap_create_flag_t create, pt_entry_t *entry)
{
	phys_addr_t pa;
	vm_page_t page;

	if (create == NO_CREATE)
		panic("pmap: pmap_create_table_and_link called with NO_CREATE");

	/* Create page table */
	if (create == PAGE_GRAB) {
		simple_unlock(&pmap_lock);
		page = vm_page_alloc_pa(0, VM_PAGE_SEL_DIRECTMAP, VM_PT_TABLE);
		simple_unlock(&vm_page_queue_free_lock);
		if (page == VM_PAGE_NULL)
			panic("pmap: cannot allocate page table");
		pa = page->phys_addr;
		memset((void *) phystokv(pa), 0, PAGE_SIZE);
		simple_lock(&pmap_lock);
		if (*entry & RISCV_PTE_V) {
			simple_unlock(&pmap_lock);
			vm_page_free_pa(page, 0);
			simple_lock(&pmap_lock);
			return;
		}
	} else {
		pa = vm_page_bootalloc(PAGE_SIZE);
		memset((void *) phystokv(pa), 0, PAGE_SIZE);
	}

	/* Link the table into entry */
	__atomic_store_n(entry, pa_to_pte(pa) | RISCV_PTE_V, __ATOMIC_RELEASE);
}

/*
 *	Simple PTE walking routine below. Only works with
 *	VPN0-level 4KiB page mappings.
 *
 *	When create is BOOT_ALLOC/PAGE_GRAB, missing intermediate
 *	page tables are allocated as necessary to reach the VPN0 PTE.
 *
 *	When create is NO_CREATE, missing intermediate page tables
 *	are not allocated. Instead, visit is called with a NULL
 *	PTE pointer for each affected virtual page.
 *
 *	For both cases, the routine expects there to not be
 *	any leaf PTEs at VPN2/1 levels. If so, it will panic.
 *
 *	TODO: For megapage and gigapage mappings, the implementation
 *	must be changed to accommodate extended behaviour,
 *	and the new contract should be documented here.
 */
static void
pmap_walk_range(pmap_t pmap, vm_offset_t virt, vm_offset_t vend,
                pmap_create_flag_t create, pmap_leaf_fn visit, void *arg)
{
	unsigned int i, page_start, page_end;

	if ((virt & PAGE_MASK) || (vend & PAGE_MASK))
		panic("pmap: attempted unaligned walk");

	if (vend < virt)
		panic("pmap: invalid walk range");

	if (virt == vend)
		return;

	vend--; /* Implementation is inclusive. */

	/* Obtain VPN2:VPN1:VPN0 value from x:VPN2:VPN1:VPN0:page_offset */
	page_start = (virt >> RISCV_VPN0_SHIFT) & ((1 << 27) - 1);
	page_end = (vend >> RISCV_VPN0_SHIFT) & ((1 << 27) - 1);

	for (i = page_start; i <= page_end; i++) {
		pt_entry_t *ppage = NULL;
		vm_offset_t va;

		/*
		 *	Walk the intermediate page tables. A missing
		 *	table will terminate the walk when create is NO_CREATE.
		 */
		do {
			pt_entry_t *tmp = &pmap->root_table[i >> 18];

			if (RISCV_PTE_IS_LEAF(*tmp))
				panic("pmap: leaf PTE reached at VPN2");

			/* L1 page table is missing */
			if (!(*tmp & RISCV_PTE_V)) {
				if (create == NO_CREATE)
					break;

				/* Create L1 page table and link */
				pmap_create_table_and_link(create, tmp);
			}

			tmp = (pt_entry_t *) phystokv(pte_to_pa(*tmp));
			tmp = &tmp[(i >> RISCV_VPN_BITS) & RISCV_VPN_MASK];

			if (RISCV_PTE_IS_LEAF(*tmp))
				panic("pmap: leaf PTE reached at VPN1");

			/* L0 page table is missing */
			if (!(*tmp & RISCV_PTE_V)) {
				if (create == NO_CREATE)
					break;

				/* Create L0 page table and link */
				pmap_create_table_and_link(create, tmp);
			}

			tmp = (pt_entry_t *) phystokv(pte_to_pa(*tmp));
			ppage = &tmp[i & RISCV_VPN_MASK];
		} while (FALSE);

		va = virt + ((vm_offset_t)(i - page_start) << PAGE_SHIFT);
		visit(va, ppage, arg);
	}
}

static void
pmap_get_leaf_walk(vm_offset_t va, pt_entry_t *pte, void *rarg)
{
	pt_entry_t **arg = (pt_entry_t **)rarg;
	*arg = pte;
}

/*
 *	Return the VPN0-level PTE slot for a virtual address.
 *	Only supports 4KiB page mappings.
 *
 *	When create is BOOT_ALLOC/PAGE_GRAB, missing intermediate
 *	page tables are allocated as necessary to reach the VPN0 PTE.
 *
 *	When create is NO_CREATE, missing intermediate page tables
 *	are not allocated. NULL is returned if the VPN0 PTE
 *	cannot be reached.
 *
 *	TODO: A leaf PTE encountered at VPN2 or VPN1 causes a panic.
 *	Supporting megapage or gigapage mappings requires an
 *	extended implementation, see the comment on function
 *	pmap_walk_range.
 */
static pt_entry_t *
pmap_get_leaf(pmap_t pmap, vm_offset_t va, pmap_create_flag_t create)
{
	pt_entry_t *entry = NULL;

	pmap_walk_range(pmap, va, va + PAGE_SIZE,
			create, pmap_get_leaf_walk, &entry);

	return entry;
}

vm_offset_t
pmap_grab_page(void)
{
	vm_offset_t page;

	if (heap_end - heap_start < PAGE_SIZE)
		panic("pmap: not enough memory to initialize Mach");

	page = heap_start;
	heap_start += PAGE_SIZE;
	return page;
}

void
pmap_discover_physical_memory(struct dtb_node *node)
{
	struct dtb_prop prop;
	phys_addr_t start;
	vm_size_t size;
	vm_size_t off = 0;

	prop = dtb_node_find_prop(node, "reg");
	assert(!DTB_IS_SENTINEL(prop));

	/*
	 *	TODO: We currently only consider a single largest
	 *	region of memory.  It appears to be a limitation
	 *	of the vm_page module, it can only handle a single
	 *	region at the given "seg_index", of which there are
	 *	only 4?
	 */
	while (off < prop.length) {
		start = dtb_prop_read_cells(&prop, node->address_cells, &off);
		size = dtb_prop_read_cells(&prop, node->size_cells, &off);
		if (size > phys_mem_size) {
			phys_mem_start = start;
			phys_mem_size = size;
		}
	}
}

static void
pmap_reserve_boot_memory(void)
{
	struct dtb_node chosen, child;
	dtb_t dtb;
	vm_size_t dtb_size;
	phys_addr_t kernel_end;

	assert(phys_mem_size != 0);
	vm_page_load(VM_PAGE_SEG_DIRECTMAP, phys_mem_start,
	             phys_mem_start + phys_mem_size);

	kernel_end = (phys_addr_t) &_end;
	dtb_get_location(&dtb, &dtb_size);

	heap_start = round_page(phys_mem_start);
	heap_end = trunc_page(phys_mem_start + phys_mem_size);
	pmap_exclude_from_bootstrap_heap(phys_mem_start, kernel_end);
	pmap_exclude_from_bootstrap_heap((phys_addr_t)dtb, (phys_addr_t)dtb + dtb_size);
	if (bootstrap_initrd.mod_end != 0) {
		if (bootstrap_initrd.mod_start < phys_mem_start ||
		    bootstrap_initrd.mod_end > phys_mem_start + phys_mem_size)
			panic("Bootstrap initrd is outside RISC-V RAM");
		pmap_exclude_from_bootstrap_heap(bootstrap_initrd.mod_start,
		                                bootstrap_initrd.mod_end);
	}

	chosen = dtb_node_by_path("/chosen");
	if (DTB_IS_SENTINEL(chosen))
		return;
	dtb_for_each_child(chosen, child) {
		struct bootstrap_module mod;

		if (!dtb_node_is_compatible(&child, "multiboot,module"))
			continue;
		bootstrap_dtb_module(&child, &mod);
		pmap_exclude_from_bootstrap_heap(mod.mod_start, mod.mod_end);
	}
}

void
pmap_bootstrap(void)
{
	pt_entry_t *root, *l1_kernel;
	vm_offset_t phys_mem_end, direct_map_start, va;
	phys_addr_t pa;
	unsigned int i, num_kernel_pages, num_giga_pages;

	kernel_pmap = &kernel_pmap_store;

	/*
	 * Paging is still disabled, so PC-relative symbol references resolve
	 * to the kernel's physical load addresses, not its linked VMAs.
	 */
	kernel_phys_start = (vm_offset_t) &__text_start;
	kernel_phys_end = (vm_offset_t) &_end;
	if (trunc_l1(kernel_phys_start) != kernel_phys_start)
		panic("pmap: kernel image is not superpage aligned");
	pmap_reserve_boot_memory();

	/* Cover the kernel image with a whole number of superpages.  */
	num_kernel_pages = (unsigned int)
		((kernel_phys_end - kernel_phys_start + RISCV_L1_SPAN - 1)
		 >> RISCV_VPN1_SHIFT);

	/*
	 *	Allocate the Sv39 root table and the kernel L1 table from
	 *	the bootstrap heap.  These are physical addresses; paging
	 *	is still disabled.  TODO: once the higher-half trampoline
	 *	lands, consumers must reach them through phystokv().
	 */
	root = (pt_entry_t *) pmap_grab_page();
	memset(root, 0, PAGE_SIZE);
	l1_kernel = (pt_entry_t *) pmap_grab_page();
	memset(l1_kernel, 0, PAGE_SIZE);

	/*
	 *	Map the kernel image at KERNEL_MAP_BASE with 2MiB
	 *	superpages: image offset O (physical
	 *	kernel_phys_start + O) maps to virtual
	 *	KERNEL_MAP_BASE + O.
	 */
	for (i = 0; i < num_kernel_pages; i++) {
		va = KERNEL_MAP_BASE + (vm_offset_t) i * RISCV_L1_SPAN;
		pa = (phys_addr_t) (kernel_phys_start
				    + (vm_offset_t) i * RISCV_L1_SPAN);
		l1_kernel[lin2vpn1(va)] = pa_to_pte(pa) | RISCV_PTE_LEAF_RWX;
	}
	root[lin2vpn2(KERNEL_MAP_BASE)] =
		pa_to_pte((phys_addr_t) l1_kernel) | RISCV_PTE_V;

	/*
	 *	Direct-map physical RAM at DIRECT_MAP_VA_BASE so that
	 *	phystokv()/kvtophys() hold: phystokv(pa) = pa +
	 *	DIRECT_MAP_VA_BASE.  Use 1GiB gigapages (one root entry
	 *	per gigabyte, e.g. root[258], root[259], ...).  The
	 *	physical range ends at phys_mem_start + phys_mem_size,
	 *	not at the bootstrap heap boundary.
	 */
	phys_mem_end = phys_mem_start + phys_mem_size;
	direct_map_start = trunc_l2(phys_mem_start);
	num_giga_pages = (unsigned int)
		((phys_mem_end - direct_map_start + RISCV_L2_SPAN - 1)
		 >> RISCV_VPN2_SHIFT);
	for (i = 0; i < num_giga_pages; i++) {
		pa = (phys_addr_t) (direct_map_start
				    + (vm_offset_t) i * RISCV_L2_SPAN);
		va = DIRECT_MAP_VA_BASE + (vm_offset_t) pa;
		root[lin2vpn2(va)] = pa_to_pte(pa) | RISCV_PTE_LEAF_RW;
	}

	/*
	 *	Temporary identity maps for the pre-paging window: the
	 *	running text, bootstrap stack, DTB and early console still
	 *	use physical addresses right after satp is enabled.  The
	 *	kernel image is covered by its containing 1GiB region.
	 */
	root[lin2vpn2(kernel_phys_start)] =
		pa_to_pte((phys_addr_t) trunc_l2(kernel_phys_start))
		| RISCV_PTE_LEAF_RWX;

#if NCPUS > 1
	pt_entry_t *secondary_root = (pt_entry_t *) pmap_grab_page();
	memcpy(secondary_root, root, PAGE_SIZE);
	riscv_secondary_satp = satp_sv39((phys_addr_t) secondary_root);
#endif

	/* Activate Sv39.  */
	satp_write(satp_sv39((phys_addr_t) root));
	sfence_vma();

	kernel_pmap = &kernel_pmap_store;
	kernel_pmap->root_table = (pt_entry_t *) phystokv(root);

	/*
	 *	The kernel map starts right after the virtual range
	 *	covered by the kernel image mapping.
	 */
	kernel_virtual_start = KERNEL_MAP_BASE
			       + (vm_offset_t) num_kernel_pages * RISCV_L1_SPAN;
	kernel_virtual_end = VM_MAX_KERNEL_ADDRESS;

	/*
	 *	WARNING: from this point onwards, do not call the
	 *	pmap_grab_page function anymore. The responsibility
	 *	of managing the physical memory has been handed over
	 *	to the VM subsystem.
	 */
	vm_page_load_heap(VM_PAGE_SEG_DIRECTMAP, heap_start, heap_end);
}

void
pmap_bootstrap_high(void)
{
	/*
	 *	We are in higher half memory now. Update stale physical
	 *	addresses. Then, remove the identity mapping of the
	 *	kernel.
	 */
	kernel_pmap = &kernel_pmap_store;
	kernel_pmap->root_table[lin2vpn2(kernel_phys_start)] = 0;
	sfence_vma();
}

#if NCPUS > 1
unsigned long
riscv_kernel_satp(void)
{
	return satp_sv39((vm_offset_t)kernel_pmap->root_table - DIRECT_MAP_VA_BASE);
}
#endif

void
pmap_virtual_space(vm_offset_t *start, vm_offset_t *end)
{
	*start = kernel_virtual_start;
	*end = kernel_virtual_end;
}

void
pmap_init(void)
{
	vm_size_t size = sizeof(*pv_heads) * vm_page_table_size();
	vm_offset_t address;

	if (kmem_alloc_wired(kernel_map, &address, size) != KERN_SUCCESS)
		panic("pmap_init: no memory for reverse mappings");
	memset((void *)address, 0, size);
	kmem_cache_init(&pv_cache, "pmap_pv", sizeof(struct pv_entry),
	                alignof(struct pv_entry), NULL, 0);
	kmem_cache_init(&pmap_cache, "pmap", sizeof(struct pmap),
	                alignof(struct pmap), NULL, 0);
	pv_heads = (struct pv_head *)address;
}

pmap_t
pmap_create(vm_size_t size)
{
	pmap_t pmap;
	vm_page_t page;
	spl_t spl;
	const unsigned int user_slots = RISCV_VPN_MASK / 2 + 1;

	if (size != 0)
		return PMAP_NULL;
	pmap = (pmap_t)kmem_cache_alloc(&pmap_cache);
	if (pmap == PMAP_NULL)
		return PMAP_NULL;
	page = vm_page_alloc_pa(0, VM_PAGE_SEL_DIRECTMAP, VM_PT_TABLE);
	simple_unlock(&vm_page_queue_free_lock);
	if (page == VM_PAGE_NULL) {
		kmem_cache_free(&pmap_cache, (vm_offset_t)pmap);
		return PMAP_NULL;
	}
	memset(pmap, 0, sizeof(*pmap));
	pmap->root_table = (pt_entry_t *)phystokv(page->phys_addr);
	pmap->ref_count = 1;
	memset(pmap->root_table, 0, user_slots * sizeof(pt_entry_t));
	spl = pmap_lock_acquire();
	memcpy(pmap->root_table + user_slots, kernel_pmap->root_table + user_slots,
	       user_slots * sizeof(pt_entry_t));
	pmap_lock_release(spl);
	return pmap;
}

static void
pmap_free_table(pt_entry_t *table, unsigned int level, unsigned int entries)
{
	unsigned int index;

	if (level != 0) {
		for (index = 0; index < entries; ++index) {
			pt_entry_t pte = table[index];

			if (pte & RISCV_PTE_V) {
				assert(!RISCV_PTE_IS_LEAF(pte));
				pmap_free_table((pt_entry_t *)phystokv(pte_to_pa(pte)),
				                level - 1, RISCV_VPN_MASK + 1);
			}
		}
	}
	vm_page_free_pa(vm_page_lookup_pa((vm_offset_t)table - DIRECT_MAP_VA_BASE), 0);
}

void
pmap_destroy(pmap_t pmap)
{
	spl_t spl;
	int references;

	if (pmap == PMAP_NULL || pmap == kernel_pmap)
		return;
	spl = pmap_lock_acquire();
	references = --pmap->ref_count;
	pmap_lock_release(spl);
	if (references != 0)
		return;
	assert(pmap->stats.resident_count == 0);
	pmap_free_table(pmap->root_table, 2, RISCV_VPN_MASK / 2 + 1);
	kmem_cache_free(&pmap_cache, (vm_offset_t)pmap);
}

void
pmap_reference(pmap_t pmap)
{
	if (pmap != PMAP_NULL && pmap != kernel_pmap) {
		spl_t spl = pmap_lock_acquire();

		pmap->ref_count++;
		pmap_lock_release(spl);
	}
}

static struct pv_head *
pv_lookup(phys_addr_t pa)
{
	if (pv_heads == NULL || vm_page_lookup_pa(pa) == VM_PAGE_NULL)
		return NULL;
	return &pv_heads[vm_page_table_index(pa)];
}

static void
pv_free_list(struct pv_entry *entries)
{
	while (entries != NULL) {
		struct pv_entry *next = entries->next;

		kmem_cache_free(&pv_cache, (vm_offset_t)entries);
		entries = next;
	}
}

static void
pmap_remove_pte(pmap_t pmap, pt_entry_t *pte, struct pv_entry **released)
{
	pt_entry_t old;

	if (!(__atomic_load_n(pte, __ATOMIC_RELAXED) & RISCV_PTE_V))
		return;
	old = __atomic_exchange_n(pte, 0, __ATOMIC_RELAXED);
	if (old & RISCV_PTE_MANAGED) {
		struct pv_head *head = pv_lookup(pte_to_pa(old));
		struct pv_entry *next, **link;

		head->history |= old & RISCV_PTE_HISTORY;
		if (head->first.pte == pte) {
			next = head->first.next;
			if (next != NULL)
				head->first = *next;
			else
				head->first.pte = NULL;
		} else {
			link = &head->first.next;
			while (*link != NULL && (*link)->pte != pte)
				link = &(*link)->next;
			assert(*link != NULL);
			next = *link;
			*link = next->next;
		}
		if (next != NULL) {
			next->next = *released;
			*released = next;
		}
	}
	pmap->stats.resident_count--;
	if (old & RISCV_PTE_WIRED)
		pmap->stats.wired_count--;
}

static pt_entry_t
pmap_prot_flags(vm_prot_t prot)
{
	pt_entry_t flags = 0;

	if (prot & VM_PROT_READ)
		flags |= RISCV_PTE_R;
	if (prot & VM_PROT_WRITE)
		flags |= RISCV_PTE_R | RISCV_PTE_W;
	if (prot & VM_PROT_EXECUTE)
		flags |= RISCV_PTE_X;
	return flags;
}

void
pmap_enter(pmap_t pmap, vm_offset_t va, phys_addr_t pa,
           vm_prot_t prot, boolean_t wired)
{
	pt_entry_t *pte, flags, history = 0;
	struct pv_head *head;
	struct pv_entry *extra = NULL, *released = NULL;
	spl_t spl;

	if (pmap == PMAP_NULL)
		return;
	if ((va & PAGE_MASK) || (pa & PAGE_MASK))
		panic("pmap_enter: unaligned address");
	assert(pmap == kernel_pmap ? va >= kernel_virtual_start : va < VM_MAX_USER_ADDRESS);
	flags = pmap_prot_flags(prot) | RISCV_PTE_V;
	if (!RISCV_PTE_IS_LEAF(flags))
		panic("pmap_enter: invalid permissions");
	if (pmap != kernel_pmap)
		flags |= RISCV_PTE_U;
	if (wired)
		flags |= RISCV_PTE_WIRED;

	head = pv_lookup(pa);
	spl = pmap_lock_acquire();
	for (;;) {
		pte = pmap_get_leaf(pmap, va, vm_page_ready() ? PAGE_GRAB : BOOT_ALLOC);
		pt_entry_t old = __atomic_load_n(pte, __ATOMIC_RELAXED);

		if ((old & RISCV_PTE_V) && pte_to_pa(old) == pa) {
			if (wired != ((old & RISCV_PTE_WIRED) != 0))
				pmap->stats.wired_count += wired ? 1 : -1;
			do {
				history = old & (RISCV_PTE_HISTORY | RISCV_PTE_MANAGED);
			} while (!__atomic_compare_exchange_n(pte, &old,
					pa_to_pte(pa) | flags | history, FALSE,
					__ATOMIC_RELAXED, __ATOMIC_RELAXED));
			goto flush;
		}
		if (head == NULL || head->first.pte == NULL || extra != NULL)
			break;
		pmap_lock_release(spl);
		extra = (struct pv_entry *)kmem_cache_alloc(&pv_cache);
		if (extra == NULL)
			panic("pmap_enter: no memory for reverse mapping");
		spl = pmap_lock_acquire();
	}
	pmap_remove_pte(pmap, pte, &released);
	if (head != NULL) {
		if (head->first.pte == NULL)
			head->first = (struct pv_entry){ pte, pmap, NULL };
		else {
			*extra = (struct pv_entry){ pte, pmap, head->first.next };
			head->first.next = extra;
			extra = NULL;
		}
		history = RISCV_PTE_MANAGED;
	} else {
		history = RISCV_PTE_A;
		if (flags & RISCV_PTE_W)
			history |= RISCV_PTE_D;
	}
	pmap->stats.resident_count++;
	if (wired)
		pmap->stats.wired_count++;

	__atomic_store_n(pte, pa_to_pte(pa) | flags | history, __ATOMIC_RELAXED);
flush:
	sfence_vma_addr(va);
#if NCPUS > 1
	riscv_remote_tlb_flush(va, PAGE_SIZE);
#endif
	pmap_lock_release(spl);
	pv_free_list(released);
	if (extra != NULL)
		kmem_cache_free(&pv_cache, (vm_offset_t)extra);
}

static void
pmap_reduce_pte(pmap_t pmap, pt_entry_t *pte, pt_entry_t keep,
		struct pv_entry **released)
{
	pt_entry_t access = __atomic_load_n(pte, __ATOMIC_RELAXED)
		& RISCV_PTE_ACCESS & keep;

	if (access == 0)
		pmap_remove_pte(pmap, pte, released);
	else
		__atomic_fetch_and(pte, ~RISCV_PTE_ACCESS | access, __ATOMIC_RELAXED);
}

static void
pmap_reduce_range(pmap_t pmap, vm_offset_t start, vm_offset_t end,
		  pt_entry_t keep)
{
	vm_offset_t addr = start;
	struct pv_entry *released = NULL;
	spl_t spl;

	if (pmap == PMAP_NULL || start >= end)
		return;
	spl = pmap_lock_acquire();
	while (addr < end) {
		pt_entry_t entry = pmap->root_table[lin2vpn2(addr)];
		pt_entry_t *table;

		if (!(entry & RISCV_PTE_V)) {
			addr = trunc_l2(addr) + RISCV_L2_SPAN;
			continue;
		}
		assert(!RISCV_PTE_IS_LEAF(entry));
		table = (pt_entry_t *)phystokv(pte_to_pa(entry));
		entry = table[lin2vpn1(addr)];
		if (!(entry & RISCV_PTE_V)) {
			addr = trunc_l1(addr) + RISCV_L1_SPAN;
			continue;
		}
		assert(!RISCV_PTE_IS_LEAF(entry));
		table = (pt_entry_t *)phystokv(pte_to_pa(entry));
		pmap_reduce_pte(pmap, &table[lin2vpn0(addr)], keep, &released);
		addr += PAGE_SIZE;
	}
	pmap_flush();
	pmap_lock_release(spl);
	pv_free_list(released);
}

void
pmap_remove(pmap_t pmap, vm_offset_t start, vm_offset_t end)
{
	pmap_reduce_range(pmap, start, end, 0);
}

void
pmap_protect(pmap_t pmap, vm_offset_t start, vm_offset_t end,
	     vm_prot_t prot)
{
	pmap_reduce_range(pmap, start, end, pmap_prot_flags(prot));
}

void
pmap_page_protect(phys_addr_t pa, vm_prot_t prot)
{
	struct pv_head *head = pv_lookup(pa);
	struct pv_entry *released = NULL;
	pt_entry_t keep = pmap_prot_flags(prot);
	spl_t spl;

	if (head == NULL || keep == RISCV_PTE_ACCESS)
		return;
	spl = pmap_lock_acquire();
	if (keep == 0) {
		while (head->first.pte != NULL)
			pmap_remove_pte(head->first.pmap, head->first.pte, &released);
	} else {
		struct pv_entry *entry = &head->first;

		while (entry != NULL && entry->pte != NULL) {
			if ((__atomic_load_n(entry->pte, __ATOMIC_RELAXED) & keep) == 0) {
				pt_entry_t *removed = entry->pte;

				pmap_remove_pte(entry->pmap, removed, &released);
				entry = &head->first;
			} else {
				__atomic_fetch_and(entry->pte, ~RISCV_PTE_ACCESS | keep,
						   __ATOMIC_RELAXED);
				entry = entry->next;
			}
		}
	}
	pmap_flush();
	pmap_lock_release(spl);
	pv_free_list(released);
}

void
pmap_change_wiring(pmap_t pmap, vm_offset_t va, boolean_t wired)
{
	pt_entry_t *pte;
	pt_entry_t old;
	spl_t spl;

	if (pmap == PMAP_NULL)
		return;
	spl = pmap_lock_acquire();
	pte = pmap_get_leaf(pmap, va,
			    NO_CREATE);
	assert(pte != NULL);
	old = __atomic_load_n(pte, __ATOMIC_RELAXED);
	assert(old & RISCV_PTE_V);
	if (wired != ((old & RISCV_PTE_WIRED) != 0)) {
		__atomic_fetch_xor(pte, RISCV_PTE_WIRED, __ATOMIC_RELAXED);
		pmap->stats.wired_count += wired ? 1 : -1;
	}
	pmap_lock_release(spl);
}

phys_addr_t
pmap_extract(pmap_t pmap, vm_offset_t va)
{
	pt_entry_t *table;
	int shift;
	spl_t spl;
	phys_addr_t pa = 0;

	if (pmap == PMAP_NULL)
		return 0;
	spl = pmap_lock_acquire();
	table = pmap->root_table;
	for (shift = RISCV_VPN2_SHIFT; shift >= PAGE_SHIFT; shift -= RISCV_VPN_BITS) {
		pt_entry_t pte = __atomic_load_n(&table[(va >> shift) & RISCV_VPN_MASK],
						__ATOMIC_RELAXED);
		if (!(pte & RISCV_PTE_V))
			break;
		if (RISCV_PTE_IS_LEAF(pte)) {
			pa = pte_to_pa(pte) + (va & ((1UL << shift) - 1));
			break;
		}
		table = (pt_entry_t *)phystokv(pte_to_pa(pte));
	}
	pmap_lock_release(spl);
	return pa;
}

void
pmap_collect(pmap_t pmap)
{
	(void) pmap;
}

int
pmap_whatis(pmap_t pmap, vm_offset_t va)
{
	return pmap_extract(pmap, va) != 0;
}

void
pmap_activate(pmap_t pmap, thread_t thread, int cpu)
{
	unsigned long satp = satp_sv39((vm_offset_t)pmap->root_table - DIRECT_MAP_VA_BASE);

	if (satp_read() != satp) {
		satp_write(satp);
		sfence_vma();
	}
}

void
pmap_deactivate(pmap_t pmap, thread_t thread, int cpu)
{
	(void) pmap;
	(void) thread;
	(void) cpu;
}

void
pmap_pageable(pmap_t pmap, vm_offset_t start, vm_offset_t end,
	      boolean_t pageable)
{
	(void) pmap;
	(void) start;
	(void) end;
	(void) pageable;
}

typedef struct
{
	vm_offset_t virt_start;
	phys_addr_t phys_start;
	pt_entry_t flags;
} pmap_map_bd_walk_t;

static void
pmap_map_bd_walk(vm_offset_t va, pt_entry_t *pte, void *rarg)
{
	pmap_map_bd_walk_t *arg = (pmap_map_bd_walk_t *) rarg;
	phys_addr_t pa = arg->phys_start
		+ (phys_addr_t)(va - arg->virt_start);

	if (*pte & RISCV_PTE_V)
		panic("pmap: leaf PTE is occupied");

	*pte = pa_to_pte(pa) | arg->flags;
}

vm_offset_t
pmap_map_bd(vm_offset_t virt, phys_addr_t start, phys_addr_t end,
	    vm_prot_t prot)
{
	pt_entry_t flags = RISCV_PTE_V | RISCV_PTE_A | RISCV_PTE_WIRED
		| pmap_prot_flags(prot);
	pmap_map_bd_walk_t arg;
	spl_t spl;

	if ((start & PAGE_MASK) || (end & PAGE_MASK))
		panic("pmap: unaligned physical range");

	if (end < start)
		panic("pmap: invalid physical range");

	if (end == start)
		return virt;

	if (prot & VM_PROT_WRITE)
		flags |= RISCV_PTE_D;

	if (!RISCV_PTE_IS_LEAF(flags))
		panic("pmap: invalid mapping");

	arg.virt_start = virt;
	arg.phys_start = start;
	arg.flags = flags;
	spl = pmap_lock_acquire();
	pmap_walk_range(kernel_pmap, virt, (end - start) + virt,
			vm_page_ready() ? PAGE_GRAB : BOOT_ALLOC,
			pmap_map_bd_walk, &arg);
	kernel_pmap->stats.resident_count += (end - start) / PAGE_SIZE;
	kernel_pmap->stats.wired_count += (end - start) / PAGE_SIZE;

	pmap_flush();
	pmap_lock_release(spl);
	return virt + (end - start);
}

static boolean_t
pmap_page_history(phys_addr_t pa, pt_entry_t mask, boolean_t clear)
{
	struct pv_head *head = pv_lookup(pa);
	struct pv_entry *entry;
	pt_entry_t history;
	spl_t spl;

	if (head == NULL)
		return FALSE;
	spl = pmap_lock_acquire();
	history = head->history;
	if (clear)
		head->history &= ~mask;
	for (entry = &head->first; entry != NULL && entry->pte != NULL; entry = entry->next) {
		if (clear)
			history |= __atomic_fetch_and(entry->pte, ~mask, __ATOMIC_RELAXED);
		else
			history |= __atomic_load_n(entry->pte, __ATOMIC_RELAXED);
	}
	if (clear)
		pmap_flush();
	pmap_lock_release(spl);
	return (history & mask) != 0;
}

void
pmap_clear_modify(phys_addr_t pa)
{
	pmap_page_history(pa, RISCV_PTE_D, TRUE);
}

boolean_t
pmap_is_modified(phys_addr_t pa)
{
	return pmap_page_history(pa, RISCV_PTE_D, FALSE);
}

void
pmap_clear_reference(phys_addr_t pa)
{
	pmap_page_history(pa, RISCV_PTE_A, TRUE);
}

boolean_t
pmap_is_referenced(phys_addr_t pa)
{
	return pmap_page_history(pa, RISCV_PTE_A, FALSE);
}

phys_addr_t
kvtophys(vm_offset_t va)
{
	return pmap_extract(kernel_pmap, va);
}

void
pmap_zero_page(phys_addr_t phys)
{
	memset((void *)phystokv(phys), 0, PAGE_SIZE);
}

void
pmap_copy_page(phys_addr_t src, phys_addr_t dst)
{
	memcpy((void *)phystokv(dst), (const void *)phystokv(src), PAGE_SIZE);
}

void
copy_to_phys(vm_offset_t src, phys_addr_t dst, int count)
{
	memcpy((void *)phystokv(dst), (const void *)src, count);
}

void
copy_from_phys(phys_addr_t src, vm_offset_t dst, int count)
{
	memcpy((void *)dst, (const void *)phystokv(src), count);
}
