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
#include <kern/bootstrap.h>
#include <kern/debug.h>
#include <kern/lock.h>
#include <kern/slab.h>
#include <mips64el/spl.h>
#include <mach/vm_prot.h>
#include <mips64el/percpu.h>
#include <mips64el/proc_reg.h>
#include <mips64el/smp.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_page.h>

typedef void (*pmap_leaf_fn)(vm_offset_t va, pt_entry_t *pte,
                             void *arg);

static struct pmap kernel_pmap_store;
pmap_t kernel_pmap;

vm_offset_t kernel_virtual_start;
vm_offset_t kernel_virtual_end;

static unsigned int tlb_entries;
static boolean_t tlb_inhibit;
def_simple_lock_data(static, pmap_lock);

extern const void _end;

static vm_offset_t heap_start;
static vm_offset_t heap_end;

#define MIPS_PTE_ACCESS (MIPS_PTE_R | MIPS_PTE_W | MIPS_PTE_X)
#define MIPS_PTE_HISTORY (MIPS_PTE_A | MIPS_PTE_D)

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
static phys_addr_t pv_heads_pa;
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
	}
	else
		pa = vm_page_bootalloc(PAGE_SIZE);

	memset((void *) phystokv(pa), 0, PAGE_SIZE);

	if (create == PAGE_GRAB) {
		simple_lock(&pmap_lock);
		if (*entry != 0) {
			simple_unlock(&pmap_lock);
			vm_page_free_pa(page, 0);
			simple_lock(&pmap_lock);
			return;
		}
	}

	/* Link the table into entry */
	*entry = pa;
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
	page_start = (virt >> MIPS_VPN0_SHIFT) & ((1 << 27) - 1);
	page_end = (vend >> MIPS_VPN0_SHIFT) & ((1 << 27) - 1);

	for (i = page_start; i <= page_end; i++) {
		pt_entry_t *ppage = NULL;
		vm_offset_t va;

		/*
		 *	Walk the intermediate page tables. A missing
		 *	table will terminate the walk when create is NO_CREATE.
		 */
		do {
			pt_entry_t *tmp = &pmap->root_table[i >> 18];

			/* L1 page table is missing */
			if (*tmp == 0) {
				if (create == NO_CREATE)
					break;

				/* Create L1 page table and link */
				pmap_create_table_and_link(create, tmp);
			}

			tmp = (pt_entry_t *) phystokv(pte_to_pa(*tmp));
			tmp = &tmp[(i >> MIPS_VPN_BITS) & MIPS_VPN_MASK];

			/* L0 page table is missing */
			if (*tmp == 0) {
				if (create == NO_CREATE)
					break;

				/* Create L0 page table and link */
				pmap_create_table_and_link(create, tmp);
			}

			tmp = (pt_entry_t *) phystokv(pte_to_pa(*tmp));
			ppage = &tmp[i & MIPS_VPN_MASK];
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

#define TLB_PAIR_MASK (2 * PAGE_SIZE - 1)
#define CONFIG1_TLB_SIZE_SHIFT 25
#define CONFIG1_TLB_SIZE_MASK 0x3f
#define CONFIG3_RXI (1 << 12)
#define PAGEGRAIN_RIE (1UL << 31)
#define PAGEGRAIN_XIE (1UL << 30)
#define PAGEGRAIN_IEC (1UL << 27)
#define ENTRYLO_RI (1UL << 63)
#define ENTRYLO_XI (1UL << 62)
#define ENTRYLO_CACHED (3 << 3)
#define ENTRYLO_UNCACHED (2 << 3)
#define ENTRYLO_DIRTY (1 << 2)
#define ENTRYLO_VALID (1 << 1)

static void
mips_tlb_invalidate(unsigned int index)
{
	cp0_write(CP0_INDEX, index);
	cp0_write(CP0_ENTRYHI, DIRECT_MAP_VA_BASE + index * 2 * PAGE_SIZE);
	cp0_write(CP0_ENTRYLO0, 0);
	cp0_write(CP0_ENTRYLO1, 0);
	asm volatile ("tlbwi; ehb" ::: "memory");
}

static void
mips_tlb_flush(void)
{
	unsigned int index;

	for (index = 0; index < tlb_entries; ++index)
		mips_tlb_invalidate(index);
	cp0_write(CP0_ENTRYHI, 0);
}

static int32_t
mips_tlb_probe(vm_offset_t va)
{
	cp0_write(CP0_ENTRYHI, va & ~TLB_PAIR_MASK);
	asm volatile ("tlbp; ehb" ::: "memory");
	return cp0_read(CP0_INDEX);
}

static void
mips_tlb_flush_addr(vm_offset_t va)
{
	int32_t index = mips_tlb_probe(va);

	if (index >= 0)
		mips_tlb_invalidate(index);
	cp0_write(CP0_ENTRYHI, 0);
}

#if NCPUS > 1
void
mips_poll_tlb(void)
{
	struct percpu *cpu = _my_percpu();
	unsigned int request = __atomic_load_n(&cpu->tlb_request, __ATOMIC_ACQUIRE);

	if (__atomic_load_n(&cpu->tlb_ack, __ATOMIC_RELAXED) != request) {
		spl_t spl = splvm();

		request = __atomic_load_n(&cpu->tlb_request, __ATOMIC_ACQUIRE);
		if (__atomic_load_n(&cpu->tlb_ack, __ATOMIC_RELAXED) != request) {
			mips_tlb_flush();
			__atomic_store_n(&cpu->tlb_ack, request, __ATOMIC_RELEASE);
		}
		splx(spl);
	}
}

void
mips_pmap_online(void)
{
	spl_t spl = pmap_lock_acquire();

	percpu_assign(tlb_online, 1);
	pmap_lock_release(spl);
}

void
mips_pmap_offline(void)
{
	spl_t spl = pmap_lock_acquire();

	percpu_assign(tlb_online, 0);
	pmap_lock_release(spl);
}

static void
mips_tlb_select(pmap_t pmap, boolean_t selected[NCPUS])
{
	for (unsigned int slot = 0; slot < NCPUS; slot++) {
		struct percpu *cpu = &percpu_array[slot];

		if (cpu->tlb_online &&
		    (pmap == kernel_pmap || pmap == cpu->current_pmap))
			selected[slot] = TRUE;
	}
}

static void
mips_tlb_shootdown(const boolean_t selected[NCPUS])
{
	struct percpu *current = _my_percpu();

	for (unsigned int slot = 0; slot < NCPUS; slot++) {
		struct percpu *cpu = &percpu_array[slot];

		if (selected[slot] && cpu != current)
			__atomic_add_fetch(&cpu->tlb_request, 1, __ATOMIC_RELEASE);
	}
	for (unsigned int slot = 0; slot < NCPUS; slot++) {
		struct percpu *cpu = &percpu_array[slot];
		unsigned int request;

		if (!selected[slot] || cpu == current)
			continue;
		request = __atomic_load_n(&cpu->tlb_request, __ATOMIC_RELAXED);
		while (__atomic_load_n(&cpu->tlb_ack, __ATOMIC_ACQUIRE) != request)
			cpu_pause();
	}
}
#endif

static void
pmap_flush(pmap_t pmap)
{
	mips_tlb_flush();
#if NCPUS > 1
	boolean_t selected[NCPUS] = { FALSE };
	mips_tlb_select(pmap, selected);
	mips_tlb_shootdown(selected);
#endif
}

static unsigned long
mips_entrylo(pt_entry_t *pte)
{
	pt_entry_t flags = pte ? *pte : 0;
	unsigned long entry;

	if ((flags & (MIPS_PTE_V | MIPS_PTE_A)) != (MIPS_PTE_V | MIPS_PTE_A))
		return 0;
	entry = (pte_to_pa(flags) >> 6) | ENTRYLO_VALID;
	entry |= flags & MIPS_PTE_CACHED ? ENTRYLO_CACHED : ENTRYLO_UNCACHED;
	if (flags & MIPS_PTE_D)
		entry |= ENTRYLO_DIRTY;
	if (tlb_inhibit) {
		if (!(flags & MIPS_PTE_R))
			entry |= ENTRYLO_RI;
		if (!(flags & MIPS_PTE_X))
			entry |= ENTRYLO_XI;
	}
	return entry;
}

static void
mips_tlb_load(pmap_t pmap, vm_offset_t va)
{
	vm_offset_t pair = va & ~TLB_PAIR_MASK;
	pt_entry_t *even = pmap_get_leaf(pmap, pair, NO_CREATE);
	pt_entry_t *odd = pmap_get_leaf(pmap, pair + PAGE_SIZE, NO_CREATE);
	int32_t index = mips_tlb_probe(pair);

	cp0_write(CP0_ENTRYLO0, mips_entrylo(even));
	cp0_write(CP0_ENTRYLO1, mips_entrylo(odd));
	if (index >= 0)
		asm volatile ("tlbwi; ehb" ::: "memory");
	else
		asm volatile ("tlbwr; ehb" ::: "memory");
	cp0_write(CP0_ENTRYHI, 0);
}

void
pmap_bootstrap(phys_addr_t ram_start, phys_addr_t ram_end)
{
	phys_addr_t root;

	vm_page_load(VM_PAGE_SEG_DIRECTMAP, 0, ram_end);
	heap_start = round_page((vm_offset_t)&_end - DIRECT_MAP_VA_BASE);
	if (heap_start < ram_start)
		heap_start = round_page(ram_start);
	heap_end = trunc_page(ram_end);
	if (bootstrap_initrd.mod_start < bootstrap_initrd.mod_end)
		pmap_exclude_from_bootstrap_heap(bootstrap_initrd.mod_start,
		                                bootstrap_initrd.mod_end);
	assert(heap_start < heap_end);
	root = pmap_grab_page();
	kernel_pmap = &kernel_pmap_store;
	kernel_pmap->root_table = (pt_entry_t *)phystokv(root);
	memset(kernel_pmap->root_table, 0, PAGE_SIZE);
	kernel_virtual_start = VM_MIN_KERNEL_ADDRESS;
	kernel_virtual_end = VM_MAX_KERNEL_ADDRESS;

	tlb_entries = ((cp0_read_sel(CP0_CONFIG, 1) >> CONFIG1_TLB_SIZE_SHIFT)
	               & CONFIG1_TLB_SIZE_MASK) + 1;
	tlb_inhibit = (cp0_read_sel(CP0_CONFIG, 3) & CONFIG3_RXI) != 0;
	mips_tlb_init();
	vm_page_load_heap(VM_PAGE_SEG_DIRECTMAP, heap_start, heap_end);
	pv_heads_pa = vm_page_bootalloc(sizeof(*pv_heads) * (ram_end >> PAGE_SHIFT));
}

void
mips_tlb_init(void)
{
	percpu_assign(current_pmap, kernel_pmap);
	if (tlb_inhibit)
		cp0_write_sel(CP0_PAGEMASK, 1, cp0_read_sel(CP0_PAGEMASK, 1) |
		              PAGEGRAIN_RIE | PAGEGRAIN_XIE | PAGEGRAIN_IEC);
	cp0_write(CP0_WIRED, 0);
	cp0_write(CP0_PAGEMASK, 0);
	mips_tlb_flush();
}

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
	struct pv_head *heads = (void *)phystokv(pv_heads_pa);

	memset(heads, 0, size);
	kmem_cache_init(&pv_cache, "pmap_pv", sizeof(struct pv_entry),
	                alignof(struct pv_entry), NULL, 0);
	kmem_cache_init(&pmap_cache, "pmap", sizeof(struct pmap),
	                alignof(struct pmap), NULL, 0);
	pv_heads = heads;
}

pmap_t
pmap_create(vm_size_t size)
{
	pmap_t pmap;
	vm_page_t page;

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
	memset(pmap->root_table, 0, PAGE_SIZE);
	return pmap;
}

static void
pmap_free_table(pt_entry_t *table, unsigned int level, unsigned int entries)
{
	unsigned int index;

	if (level != 0) {
		for (index = 0; index < entries; ++index) {
			pt_entry_t pte = table[index];

			if (pte != 0) {
				pmap_free_table((pt_entry_t *)phystokv(pte_to_pa(pte)),
				                level - 1, MIPS_VPN_MASK + 1);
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
	pmap_free_table(pmap->root_table, 2, MIPS_VPN_MASK + 1);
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
	pt_entry_t old = *pte;

	if (!(old & MIPS_PTE_V))
		return;
	if (old & MIPS_PTE_MANAGED) {
		struct pv_head *head = pv_lookup(pte_to_pa(old));
		struct pv_entry *next, **link;

		head->history |= old & MIPS_PTE_HISTORY;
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
	if (old & MIPS_PTE_WIRED)
		pmap->stats.wired_count--;
	*pte = 0;
}

static pt_entry_t
pmap_prot_flags(vm_prot_t prot)
{
	pt_entry_t flags = 0;

	if (prot & VM_PROT_READ)
		flags |= MIPS_PTE_R;
	if (prot & VM_PROT_WRITE)
		flags |= MIPS_PTE_R | MIPS_PTE_W;
	if (prot & VM_PROT_EXECUTE)
		flags |= MIPS_PTE_X;
	return flags;
}

static pt_entry_t
pmap_access_flags(pt_entry_t flags)
{
	if (!(flags & MIPS_PTE_W))
		flags &= ~MIPS_PTE_D;
	return flags;
}

boolean_t
pmap_fault_fixup(pmap_t pmap, vm_offset_t va, vm_prot_t prot)
{
	pt_entry_t *pte;
	pt_entry_t access;
	boolean_t handled = FALSE;
	spl_t spl = pmap_lock_acquire();

	pte = pmap_get_leaf(pmap, trunc_page(va), NO_CREATE);
	access = pmap_prot_flags(prot);
	pt_entry_t missing = MIPS_PTE_A |
	                     ((prot & VM_PROT_WRITE) ? MIPS_PTE_D : 0);
	if (pte != NULL && (*pte & MIPS_PTE_V) &&
	    (*pte & access) == access) {
		*pte |= missing;
		mips_tlb_load(pmap, va);
		handled = TRUE;
	}
	pmap_lock_release(spl);
	return handled;
}

void
pmap_enter(pmap_t pmap, vm_offset_t va, phys_addr_t pa,
           vm_prot_t prot, boolean_t wired)
{
	pt_entry_t *pte, flags, history = 0;
	struct pv_head *head;
	struct pv_entry *extra = NULL;
	struct pv_entry *released = NULL;
	boolean_t replace;
	boolean_t cached;
	spl_t spl;

	if (pmap == PMAP_NULL)
		return;
	if ((va & PAGE_MASK) || (pa & PAGE_MASK))
		panic("pmap_enter: unaligned address");
	assert(pmap == kernel_pmap ? va >= kernel_virtual_start : va < VM_MAX_USER_ADDRESS);
	flags = pmap_prot_flags(prot) | MIPS_PTE_V | MIPS_PTE_CACHED;
	if (!(flags & MIPS_PTE_ACCESS))
		panic("pmap_enter: invalid permissions");
	if (wired)
		flags |= MIPS_PTE_WIRED;

	head = pv_lookup(pa);
	spl = pmap_lock_acquire();
	for (;;) {
		pte = pmap_get_leaf(pmap, va, vm_page_ready() ? PAGE_GRAB : BOOT_ALLOC);
		replace = (*pte & MIPS_PTE_V) != 0;
		cached = replace && (*pte & MIPS_PTE_A) != 0;
		if (replace && pte_to_pa(*pte) == pa) {
			if (wired != ((*pte & MIPS_PTE_WIRED) != 0))
				pmap->stats.wired_count += wired ? 1 : -1;
			history = *pte & (MIPS_PTE_HISTORY | MIPS_PTE_MANAGED);
			goto install;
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
		history = MIPS_PTE_MANAGED;
	} else {
		history = MIPS_PTE_A;
		if (flags & MIPS_PTE_W)
			history |= MIPS_PTE_D;
	}
	pmap->stats.resident_count++;
	if (wired)
		pmap->stats.wired_count++;

install:
	if (pmap == kernel_pmap)
		history |= MIPS_PTE_A | MIPS_PTE_D;
	*pte = pmap_access_flags(pa_to_pte(pa) | flags | history);
	if (cached) {
		mips_tlb_flush_addr(va);
#if NCPUS > 1
		boolean_t selected[NCPUS] = { FALSE };
		mips_tlb_select(pmap, selected);
		mips_tlb_shootdown(selected);
#endif
	}
	pmap_lock_release(spl);
	pv_free_list(released);
	if (extra != NULL)
		kmem_cache_free(&pv_cache, (vm_offset_t)extra);
}

static boolean_t
pmap_reduce_pte(pmap_t pmap, pt_entry_t *pte, pt_entry_t keep,
		struct pv_entry **released)
{
	pt_entry_t old = *pte;
	pt_entry_t access = old & MIPS_PTE_ACCESS & keep;

	if (access == 0)
		pmap_remove_pte(pmap, pte, released);
	else
		*pte = pmap_access_flags((*pte & ~MIPS_PTE_ACCESS) | access);
	return (old & (MIPS_PTE_V | MIPS_PTE_A)) == (MIPS_PTE_V | MIPS_PTE_A) && old != *pte;
}

static void
pmap_reduce_range(pmap_t pmap, vm_offset_t start, vm_offset_t end,
		  pt_entry_t keep)
{
	vm_offset_t addr = start;
	struct pv_entry *released = NULL;
	boolean_t flush = FALSE;
	spl_t spl;

	if (pmap == PMAP_NULL || start >= end)
		return;
	spl = pmap_lock_acquire();
	while (addr < end) {
		pt_entry_t entry = pmap->root_table[lin2vpn2(addr)];
		pt_entry_t *table;

		if (entry == 0) {
			addr = trunc_l2(addr) + MIPS_L2_SPAN;
			continue;
		}
		table = (pt_entry_t *)phystokv(pte_to_pa(entry));
		entry = table[lin2vpn1(addr)];
		if (entry == 0) {
			addr = trunc_l1(addr) + MIPS_L1_SPAN;
			continue;
		}
		table = (pt_entry_t *)phystokv(pte_to_pa(entry));
		flush |= pmap_reduce_pte(pmap, &table[lin2vpn0(addr)], keep, &released);
		addr += PAGE_SIZE;
	}
	if (flush)
		pmap_flush(pmap);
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
	pt_entry_t keep = pmap_prot_flags(prot);
	struct pv_entry *released = NULL;
	boolean_t flush = FALSE;
#if NCPUS > 1
	boolean_t selected[NCPUS] = { FALSE };
#endif
	spl_t spl;

	if (head == NULL || keep == MIPS_PTE_ACCESS)
		return;
	spl = pmap_lock_acquire();
	for (struct pv_entry *entry = &head->first;
	     entry != NULL && entry->pte != NULL;) {
		boolean_t remove = (*entry->pte & keep) == 0;

		pmap_t pmap = entry->pmap;
		if (pmap_reduce_pte(pmap, entry->pte, keep, &released)) {
			flush = TRUE;
#if NCPUS > 1
			mips_tlb_select(pmap, selected);
#endif
		}
		if (remove)
			entry = &head->first;
		else
			entry = entry->next;
	}
	if (flush) {
#if NCPUS > 1
		if (selected[_my_percpu() - percpu_array])
			mips_tlb_flush();
		mips_tlb_shootdown(selected);
#else
		mips_tlb_flush();
#endif
	}
	pmap_lock_release(spl);
	pv_free_list(released);
}

void
pmap_change_wiring(pmap_t pmap, vm_offset_t va, boolean_t wired)
{
	pt_entry_t *pte;
	spl_t spl;

	if (pmap == PMAP_NULL)
		return;
	spl = pmap_lock_acquire();
	pte = pmap_get_leaf(pmap, va,
			    NO_CREATE);
	assert(pte != NULL && (*pte & MIPS_PTE_V));
	if (wired != ((*pte & MIPS_PTE_WIRED) != 0)) {
		*pte ^= MIPS_PTE_WIRED;
		pmap->stats.wired_count += wired ? 1 : -1;
	}
	pmap_lock_release(spl);
}

phys_addr_t
pmap_extract(pmap_t pmap, vm_offset_t va)
{
	pt_entry_t *pte;
	spl_t spl;
	phys_addr_t pa = 0;

	if (pmap == PMAP_NULL)
		return 0;
	if (pmap == kernel_pmap && va >= DIRECT_MAP_VA_BASE &&
	    va - DIRECT_MAP_VA_BASE < VM_PAGE_DIRECTMAP_LIMIT)
		return va - DIRECT_MAP_VA_BASE;
	spl = pmap_lock_acquire();
	pte = pmap_get_leaf(pmap, trunc_page(va), NO_CREATE);
	if (pte != NULL && (*pte & MIPS_PTE_V))
		pa = pte_to_pa(*pte) + (va & PAGE_MASK);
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
	spl_t spl = pmap_lock_acquire();

	if (percpu_get(pmap_t, current_pmap) != pmap) {
		percpu_assign(current_pmap, pmap);
		mips_tlb_flush();
	}
	pmap_lock_release(spl);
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

	if (*pte & MIPS_PTE_V)
		panic("pmap: leaf PTE is occupied");

	*pte = pa_to_pte(pa) | arg->flags;
}

vm_offset_t
pmap_map_bd(vm_offset_t virt, phys_addr_t start, phys_addr_t end,
	    vm_prot_t prot)
{
	pt_entry_t flags = MIPS_PTE_V | MIPS_PTE_A | pmap_prot_flags(prot);
	pmap_map_bd_walk_t arg;
	spl_t spl;

	if ((start & PAGE_MASK) || (end & PAGE_MASK))
		panic("pmap: unaligned physical range");

	if (end < start)
		panic("pmap: invalid physical range");

	if (end == start)
		return virt;

	if (prot & VM_PROT_WRITE)
		flags |= MIPS_PTE_D;

	if (!(flags & MIPS_PTE_ACCESS))
		panic("pmap: invalid mapping");

	arg.virt_start = virt;
	arg.phys_start = start;
	arg.flags = pmap_access_flags(flags);
	spl = pmap_lock_acquire();
	pmap_walk_range(kernel_pmap, virt, (end - start) + virt,
			vm_page_ready() ? PAGE_GRAB : BOOT_ALLOC,
			pmap_map_bd_walk, &arg);

	/* Flush hardware VMA cache, as we just updated it. */
	pmap_flush(kernel_pmap);
	pmap_lock_release(spl);
	return virt + (end - start);
}

static boolean_t
pmap_page_history(phys_addr_t pa, pt_entry_t mask, boolean_t clear)
{
	struct pv_head *head = pv_lookup(pa);
	struct pv_entry *entry;
	pt_entry_t history;
	boolean_t flush = FALSE;
#if NCPUS > 1
	boolean_t selected[NCPUS] = { FALSE };
#endif
	spl_t spl;

	if (head == NULL)
		return FALSE;
	spl = pmap_lock_acquire();
	history = head->history;
	if (clear)
		head->history &= ~mask;
	for (entry = &head->first; entry != NULL && entry->pte != NULL; entry = entry->next) {
		history |= *entry->pte;
		if (clear && entry->pmap != kernel_pmap && (*entry->pte & mask)) {
			*entry->pte &= ~mask;
			flush = TRUE;
#if NCPUS > 1
			mips_tlb_select(entry->pmap, selected);
#endif
		}
	}
	if (flush) {
#if NCPUS > 1
		if (selected[_my_percpu() - percpu_array])
			mips_tlb_flush();
		mips_tlb_shootdown(selected);
#else
		mips_tlb_flush();
#endif
	}
	pmap_lock_release(spl);
	return (history & mask) != 0;
}

void
pmap_clear_modify(phys_addr_t pa)
{
	pmap_page_history(pa, MIPS_PTE_D, TRUE);
}

boolean_t
pmap_is_modified(phys_addr_t pa)
{
	return pmap_page_history(pa, MIPS_PTE_D, FALSE);
}

void
pmap_clear_reference(phys_addr_t pa)
{
	pmap_page_history(pa, MIPS_PTE_A, TRUE);
}

boolean_t
pmap_is_referenced(phys_addr_t pa)
{
	return pmap_page_history(pa, MIPS_PTE_A, FALSE);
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
