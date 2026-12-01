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

#include "arm/timer.h"
#include "aarch64/irq.h"
#include "aarch64/percpu.h"
#include "aarch64/mach_param.h" /* HZ */
#include <kern/thread.h>
#include <kern/assert.h>
#include <kern/mach_clock.h>
#include <string.h>

static unsigned cnt_freq;			/* frequency, timer ticks per second */
static uint64_t read_counter(void)
{
	uint64_t counter;

	asm volatile("isb\n\tmrs %0, CNTPCT_EL0" : "=r"(counter));
	return counter;
}

uint32_t hpclock_read_counter(void)
{
	return read_counter();
}

uint64_t hpclock_ticks_to_nsec(uint32_t ticks)
{
	return cnt_freq ? (uint64_t) ticks * 1000000000 / cnt_freq : 0;
}

static void set_up_next_interrupt(void)
{
	asm volatile(
		"msr	CNTP_CVAL_EL0, %0"
		:: "r"(percpu_get(uint64_t, last_timer_count) + cnt_freq / HZ));
}

void startrtclock(void)
{
	assert(cnt_freq >= HZ);
	percpu_assign(last_timer_count, read_counter());
	set_up_next_interrupt();

	asm volatile(
		"msr	CNTP_CTL_EL0, %0"
		:: "r"(1)
	);
}

static void cnt_handle_irq(struct irq_src *)
{
	uint64_t	last_pct = percpu_get(uint64_t, last_timer_count);
	uint64_t	now = read_counter();
	unsigned int	usec;
	boolean_t	from_el0;

	percpu_assign(last_timer_count, now);
	usec = (now - last_pct) * 1000000 / cnt_freq;

	from_el0 = percpu_get(boolean_t, in_irq_from_el0);
	if (from_el0)
		clock_interrupt(usec, TRUE, TRUE, current_thread()->pcb->ats.pc);
	else
		clock_interrupt(usec, FALSE, TRUE, 0);

	set_up_next_interrupt();
}

void cnt_set_interrupt_parent(dtb_node_t node, struct irq_ctlr *ctlr)
{
	struct dtb_prop		prop;
	struct irq_desc_dt	desc;
	static struct irq_src	src;

	prop = dtb_node_find_prop(node, "interrupts");
	assert(!DTB_IS_SENTINEL(prop));

	desc.type = IRQ_DESC_TYPE_DT;
	desc.prop = &prop;

	src.handle_irq = cnt_handle_irq;
	ctlr->add_src(ctlr, &src, (struct irq_desc *) &desc);
}

void cnt_init(dtb_node_t node)
{
	struct dtb_prop	prop;

	asm("mrs %0, CNTFRQ_EL0" : "=r"(cnt_freq));

	dtb_for_each_prop (*node, prop) {
		if (!strcmp(prop.name, "clock-frequency")) {
			vm_offset_t	off = 0;
			cnt_freq = dtb_prop_read_cells(&prop, 1, &off);
		}
	}
}
