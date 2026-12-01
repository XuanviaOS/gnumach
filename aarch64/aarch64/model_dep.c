/*
 * Copyright (c) 2024 Free Software Foundation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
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

#include "aarch64/model_dep.h"
#include "aarch64/locore.h"
#include "aarch64/hwcaps.h"
#include "aarch64/fpu.h"
#include "aarch64/mp_desc.h"
#include "aarch64/bits/spsr.h"
#include "arm/gic-v2.h"
#include "arm/pl011.h"
#include "arm/psci.h"
#include <device/dtb.h>
#include <device/virtio_blk.h>
#include <mach/machine.h>
#include <kern/printf.h>
#include <kern/mach_clock.h>
#include <kern/startup.h>
#include <kern/bootstrap.h>
#include <kern/boot_script.h>
#include <kern/smp.h>
#include <aarch64/smp.h>
#include <string.h>

#include <device/intr.h>	/* FIXME */

/* Some ELF definitions, for applying relocations.  */

#define R_AARCH64_NONE		0
#define R_AARCH64_RELATIVE	1027

typedef uint64_t	Elf64_Addr;
typedef uint64_t	Elf64_Xword;
typedef int64_t		Elf64_Sxword;

typedef struct
{
	Elf64_Addr	r_offset;
	Elf64_Xword	r_info;
	Elf64_Sxword	r_addend;
} Elf64_Rela;




const char *kernel_cmdline;

int spl_init;

void machine_idle(int mycpu)
{
#ifdef MACH_HYP
	hyp_idle();
#else
	// assert(cpu == cpu_number());
	asm volatile("wfi");
#endif
}

void halt_cpu(void)
{
#ifdef MACH_HYP
	hyp_halt();
#else
	/* Try PSCI.  */
	psci_cpu_off();
	/* Disable interrupts and WFI forever.  */
	asm volatile(
		"msr	DAIFSet, #15\n"
		"0:\n\t"
		"wfi\n\t"
		"b	0b"
	);
	__builtin_unreachable();
#endif
}

void halt_all_cpus(boolean_t reboot)
{
	if (reboot)
		psci_system_reset();
	else
		psci_system_off();

	/* TODO halt _all_ CPUs. */
	printf("Shutdown completed successfully, now in tight loop.\n");
	printf("You can safely power off the system or hit ctl-alt-del to reboot\n");
	halt_cpu();
}

/* FIXME */
static struct irq_ctlr *interrupt_controller;

#if NCPUS > 1
static uint64_t cpu_affinity[NCPUS];
static unsigned int cpu_gic_target[NCPUS];
static char secondary_stacks[NCPUS][KERNEL_STACK_SIZE] __attribute__((aligned(16)));
static struct secondary_context {
	uint64_t mair, tcr, ttbr0, ttbr1, sctlr, stack, entry, cpu;
} secondary_contexts[NCPUS - 1];

extern void aarch64_secondary_entry(void);
extern uint64_t aarch64_boot_ttbr0;

static uint64_t aarch64_mpidr(void)
{
	uint64_t mpidr;

	asm("mrs %0, MPIDR_EL1" : "=r"(mpidr));
	return mpidr & 0xff00ffffffUL;
}

static void __attribute__((noinline, noclone)) aarch64_discover_cpus(void)
{
	struct dtb_node cpus = dtb_node_by_path("/cpus");
	struct dtb_node node;
	unsigned int count = 1;
	uint64_t el;

	asm("mrs %0, CurrentEL" : "=r"(el));
	if (el != SPSR_MAKE_EL(1) || !psci_can_start_cpu() || DTB_IS_SENTINEL(cpus))
		return;

	cpu_affinity[0] = aarch64_mpidr();
	dtb_for_each_child(cpus, node) {
		struct dtb_prop reg = dtb_node_find_prop(&node, "reg");
		struct dtb_prop method = dtb_node_find_prop(&node, "enable-method");
		struct dtb_prop status = dtb_node_find_prop(&node, "status");
		vm_offset_t offset = 0;
		uint64_t affinity;
		unsigned int cpu;

		if (count == NCPUS)
			break;
		if (DTB_IS_SENTINEL(reg) || node.address_cells == 0 || node.address_cells > 2
		    || reg.length != node.address_cells * sizeof(dtb_uint32_t)
		    || DTB_IS_SENTINEL(method) || method.length != sizeof("psci")
		    || memcmp(method.data, "psci", sizeof("psci")))
			continue;
		if (!DTB_IS_SENTINEL(status)
		    && (status.length != sizeof("okay") || memcmp(status.data, "okay", sizeof("okay"))))
			continue;
		affinity = dtb_prop_read_cells(&reg, node.address_cells, &offset);
		for (cpu = 0; cpu < count && cpu_affinity[cpu] != affinity; cpu++)
			;
		if (cpu != count)
			continue;
		cpu_affinity[count] = affinity;
		machine_slot[count].is_cpu = TRUE;
		machine_slot[count].cpu_type = CPU_TYPE_ARM64;
		count++;
	}

	smp_set_numcpus(count);
}

static void __attribute__((noreturn)) aarch64_secondary_main(unsigned long cpu)
{
	init_percpu(cpu);
	percpu_assign(shutdown_stack, (uintptr_t) secondary_stacks[cpu] + KERNEL_STACK_SIZE);
	load_exception_vector_table();
	cpu_gic_target[cpu] = gic_v2_enable_cpu(interrupt_controller);
	assert(cpu_gic_target[cpu] != 0);
	cpu_launch_first_thread(THREAD_NULL);
}

static void aarch64_wait_online(unsigned int cpu)
{
	processor_t processor = cpu_to_processor(cpu);
	uint32_t started = hpclock_read_counter();

	for (;;) {
		boolean_t running;
		spl_t spl = splsched();

		processor_lock(processor);
		running = machine_slot[cpu].running;
		processor_unlock(processor);
		splx(spl);
		if (running)
			return;
		if (hpclock_ticks_to_nsec(hpclock_read_counter() - started) >= 1000000000ULL)
			panic("AArch64 CPU %u: timed out starting CPU", cpu);
		cpu_pause();
	}
}

void start_other_cpus(void)
{
	unsigned int ncpus = smp_get_numcpus();
	if (ncpus == 1)
		return;
	cpu_gic_target[0] = gic_v2_enable_cpu(interrupt_controller);
	assert(cpu_gic_target[0] != 0);
	for (unsigned int cpu = 1; cpu < ncpus; cpu++) {
		struct secondary_context *context = &secondary_contexts[cpu - 1];
		int result;

		asm("mrs %0, MAIR_EL1" : "=r"(context->mair));
		asm("mrs %0, TCR_EL1" : "=r"(context->tcr));
		asm("mrs %0, TTBR1_EL1" : "=r"(context->ttbr1));
		asm("mrs %0, SCTLR_EL1" : "=r"(context->sctlr));
		context->ttbr0 = aarch64_boot_ttbr0;
		context->stack = (uintptr_t) secondary_stacks[cpu] + KERNEL_STACK_SIZE;
		context->entry = (uintptr_t) aarch64_secondary_main;
		context->cpu = cpu;
		asm volatile("dsb sy" ::: "memory");
		result = psci_cpu_on(cpu_affinity[cpu], kvtophys(aarch64_secondary_entry),
		                     kvtophys(context));
		if (result != 0) {
			printf("AArch64 CPU %u: PSCI CPU_ON failed (%d)\n", cpu, result);
			machine_slot[cpu].is_cpu = FALSE;
		} else
			aarch64_wait_online(cpu);
	}
}

void init_ast_check(const processor_t processor)
{
}

void cause_ast_check(const processor_t processor)
{
	gic_v2_send_ast(interrupt_controller, cpu_gic_target[processor->slot_num]);
}

kern_return_t cpu_control(int cpu, const int *info, unsigned int count)
{
	return KERN_FAILURE;
}
#endif

static void __attribute__((noinline, noclone)) apply_runtime_relocations(void)
{
	extern const Elf64_Rela	__rela_start[] __attribute__((visibility("hidden")));
	extern const Elf64_Rela	__rela_end[] __attribute__((visibility("hidden")));
	extern const char	__text_start[] __attribute__((visibility("hidden")));

	const Elf64_Rela	*rela;
	Elf64_Addr		*addr;
	Elf64_Addr		slide;

	/* TODO: This assumes we're linked at base address 0x0.  */
	slide = (Elf64_Addr) __text_start;

	for (rela = __rela_start; rela != __rela_end; rela++) {
		switch (rela->r_info) {
			case R_AARCH64_NONE:
				/* Nothing to do.  */
				break;
			case R_AARCH64_RELATIVE:
				addr = (Elf64_Addr *)(slide + rela->r_offset);
				*addr = slide + rela->r_addend;
				break;
			default:
				panic("Unimplemented relocation type\n");
		}
	}
}

static void print_model(const char *model)
{
	const char	*c;
	boolean_t	seen_comma = FALSE;

	printf("Model name: ");
	for (c = model; *c; c++) {
		if (!seen_comma && *c == ',') {
			printf(" ");
			seen_comma = TRUE;
		} else {
			printf("%c", *c);
		}
	}
	printf("\n");
}

static void walk_dtb_visit_node(
	dtb_node_t 		node,
	dtb_ranges_map_t	map)
{
	struct dtb_node		child;
	struct dtb_ranges_map	nmap;
	boolean_t		have_nmap = FALSE;

	if (dtb_node_is_compatible(node, "arm,pl011")) {
		pl011_init(node, map);
	} else if (dtb_node_is_compatible(node, "arm,armv8-timer")) {
		cnt_init(node);
		/* FIXME */
		if (interrupt_controller)
			cnt_set_interrupt_parent(node, interrupt_controller);
	} else if (gic_v2_is_compatible(node)) {
		interrupt_controller = gic_v2_init(node, map);
	} else if (psci_is_compatible(node)) {
		psci_init(node);
	} else if (dtb_node_is_compatible(node, "simple-bus")) {
		nmap = dtb_node_make_ranges_map(node);
		nmap.next = map;
		have_nmap = TRUE;
	}

	dtb_for_each_child (*node, child) {
		walk_dtb_visit_node(&child, have_nmap ? &nmap : map);
	}
}

static void walk_dtb(void)
{
	struct dtb_node	node;
	struct dtb_prop	prop;

	node = dtb_root_node();
	/*
	 *	Look at root node's properties.
	 */
	dtb_for_each_prop (node, prop) {
		if (!strcmp(prop.name, "model")) {
			print_model(prop.data);
		}
	}

	/*
	 *	Look at top-level nodes and their props.
	 */
	dtb_for_each_child (node, node) {
		walk_dtb_visit_node(&node, NULL);
	}
}

/*
 *	Find devices.  The system is alive.
 */
void machine_init(void)
{
	fpu_init();

	/* Note that the kernel is entered with IRQ/FIQ masked.  */
	spl7_irq();
	spl_init = TRUE;

	walk_dtb();
	virtio_blk_mmio_init();

	/* FIXME */
	assert(interrupt_controller != NULL);
	gic_v2_enable(interrupt_controller);
}

static void early_dtb_walk_visit_node(
	dtb_node_t 		node,
	dtb_ranges_map_t	map)
{
	struct dtb_node		child;
	struct dtb_ranges_map	nmap;
	boolean_t		have_nmap = FALSE;

	if (dtb_node_is_compatible(node, "arm,pl011")) {
		pl011_early_init(node, map);
	} else if (psci_is_compatible(node)) {
		psci_init(node);
	} else if (dtb_node_is_compatible(node, "simple-bus")) {
		nmap = dtb_node_make_ranges_map(node);
		nmap.next = map;
		have_nmap = TRUE;
	}

	dtb_for_each_child (*node, child) {
		early_dtb_walk_visit_node(&child, have_nmap ? &nmap : map);
	}
}

static void early_dtb_walk(void)
{
	struct dtb_node	node;
	struct dtb_prop	prop;

	node = dtb_root_node();

	/*
	 *	Look at top-level nodes and their props.
	 */
	dtb_for_each_child (node, node) {
		if (!strcmp(node.name, "chosen") || !strncmp(node.name, "chosen@", 7)) {
			prop = dtb_node_find_prop(&node, "bootargs");
			if (!DTB_IS_SENTINEL(prop))
				kernel_cmdline = (const char *) prop.data;
			/* TODO: /chosen/kaslr-seed */
			continue;
		}
		dtb_for_each_prop(node, prop) {
			if (!strcmp(prop.name, "device_type")
			    && !strcmp(prop.data, "memory"))
				pmap_discover_physical_memory(&node);
		}
		early_dtb_walk_visit_node(&node, NULL);
	}
}

static void print_el(void)
{
	long		current_el;
	unsigned short	el;

	asm("mrs %0, CurrentEL" : "=r"(current_el));
	el = SPSR_EL(current_el);

	printf("Booting in EL%d\n", el);
}

void __attribute__((noreturn)) c_boot_entry(dtb_t dtb)
{
	kern_return_t		kr;
	extern const char	version[];

	apply_runtime_relocations();

	kr = dtb_load(dtb);
	assert(kr == KERN_SUCCESS);

	hwcaps_init();
	early_dtb_walk();
	bootstrap_read_fdt_initrd();
	pmap_bootstrap();
	/*
	 *	Now running with MMU from highmem, re-load things.
	 */
	asm volatile("" ::: "memory");
	apply_runtime_relocations();

	dtb = (dtb_t) phystokv(dtb);
	kr = dtb_load(dtb);
	assert(kr == KERN_SUCCESS);

	init_percpu(0);
#if NCPUS > 1
	percpu_assign(shutdown_stack, (uintptr_t) secondary_stacks[0] + KERNEL_STACK_SIZE);
#endif
	pmap_bootstrap_misc();
	load_exception_vector_table();

	/*
	 *	We should be able to use kmsg/cnputc now, even though
	 *	it doesn't yet go anywhere.
	 *	So before we do anything else, print the hello message.
	 */
	printf("%s\n", version);

	if (kernel_cmdline == NULL)
		kernel_cmdline = "";
	else
		kernel_cmdline = (const char *) phystokv(kernel_cmdline);
	printf("Kernel command line: %s\n", kernel_cmdline);

	print_el();

	machine_slot[0].is_cpu = TRUE;
	machine_slot[0].cpu_type = CPU_TYPE_ARM64;
#if NCPUS > 1
	aarch64_discover_cpus();
#endif

	setup_main();
	__builtin_unreachable();
}

vm_offset_t timemmap(dev_t dev, vm_offset_t off, vm_prot_t prot)
{
	extern time_value_t	*mtime;

	if (prot != VM_PROT_READ || off != 0)
		return (vm_offset_t) -1;
	return pmap_extract(kernel_pmap, (vm_offset_t) mtime);
}

vm_offset_t memmmap(dev_t dev, vm_offset_t off, vm_prot_t prot)
{
	if (!vm_page_aligned(off))
		return -1;

	return off;
}
