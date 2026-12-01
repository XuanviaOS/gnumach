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

#include "aarch64/fpu.h"
#include "aarch64/locore.h"
#include "aarch64/spl.h"
#include <kern/slab.h>
#include <string.h>

#define FPEN_TRAP_MASK			0x300000
#define FPEN_TRAP_EL01			0x000000	/* trap FP at EL0 & EL1 */
#define FPEN_TRAP_EL0			0x100000	/* trap FP at EL0 */
#define FPEN_TRAP_NONE			0x300000	/* don't trap FP */

static struct kmem_cache	fpu_cache;

static void fpu_save_state(void);

void fpu_init(void)
{
	kmem_cache_init(&fpu_cache, "fpu", sizeof(struct aarch64_float_state), alignof(struct aarch64_float_state), NULL, 0);
}

static void fpen(boolean_t enable)
{
	uint64_t	cpacr;

	asm("mrs %0, CPACR_EL1" : "=r"(cpacr));

	if (enable)
		cpacr = (cpacr & ~FPEN_TRAP_MASK) | FPEN_TRAP_NONE;
	else
		cpacr = (cpacr & ~FPEN_TRAP_MASK) | FPEN_TRAP_EL01;

	asm volatile("msr CPACR_EL1, %0" :: "r"(cpacr));
	asm volatile("isb");
}

void fpu_switch_context(thread_t new)
{
	thread_t	fpu_thread;

	fpu_thread = percpu_get(thread_t, fpu_thread);
#if NCPUS > 1
	if (new != fpu_thread && fpu_thread != THREAD_NULL) {
		fpu_save_state();
		percpu_assign(fpu_thread, THREAD_NULL);
	}
#endif
	fpen(new == fpu_thread);
}

static kern_return_t fpu_alloc(pcb_t pcb)
{
	if (pcb->afs)
		return KERN_SUCCESS;

	pcb->afs = (struct aarch64_float_state *) kmem_cache_alloc(&fpu_cache);
	if (!pcb->afs)
		return KERN_RESOURCE_SHORTAGE;
	memset(pcb->afs, 0, sizeof(*pcb->afs));
	return KERN_SUCCESS;
}

static void fpu_save_state(void)
{
	thread_t	fpu_thread;
	pcb_t		pcb;

	fpu_thread = percpu_get(thread_t, fpu_thread);
	if (fpu_thread == THREAD_NULL)
		return;

	pcb = fpu_thread->pcb;
	assert(pcb->afs != NULL);
	_fpu_save_state(pcb->afs);
}

kern_return_t fpu_access_trap(void)
{
	thread_t	thread = current_thread();
	kern_return_t	result = fpu_alloc(thread->pcb);
	spl_t		spl;

	if (result != KERN_SUCCESS)
		return result;

	spl = splsched();
	fpen(TRUE);
	fpu_save_state();
	_fpu_load_state(thread->pcb->afs);
	percpu_assign(fpu_thread, thread);
	splx(spl);
	return KERN_SUCCESS;
}

void fpu_flush_state_read(thread_t thread)
{
	spl_t		spl;

	spl = splsched();
	if (thread == percpu_get(thread_t, fpu_thread)) {
		fpen(TRUE);
		fpu_save_state();
		if (thread != current_thread())
			fpen(FALSE);
	}
	splx(spl);
}

kern_return_t fpu_flush_state_write(thread_t thread)
{
	kern_return_t	result;
	spl_t		spl;

	result = fpu_alloc(thread->pcb);
	if (result != KERN_SUCCESS)
		return result;

	spl = splsched();
	if (thread == percpu_get(thread_t, fpu_thread)) {
		percpu_assign(fpu_thread, THREAD_NULL);
		fpen(FALSE);
	}
	splx(spl);
	return KERN_SUCCESS;
}

void fpu_free(thread_t thread)
{
	spl_t		spl;

	if (thread->pcb->afs == NULL)
		return;
	spl = splsched();
	if (thread == percpu_get(thread_t, fpu_thread)) {
		percpu_assign(fpu_thread, THREAD_NULL);
		fpen(FALSE);
	}
	splx(spl);
	kmem_cache_free(&fpu_cache, (vm_offset_t) thread->pcb->afs);
}
