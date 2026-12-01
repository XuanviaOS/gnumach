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

#ifndef _MIPS64EL_PERCPU_
#define _MIPS64EL_PERCPU_


struct percpu;

#include <kern/cpu_number.h>

#define _my_percpu()			(&percpu_array[cpu_number()])

#define percpu_assign(stm, val)		_my_percpu()->stm = (val)
#define percpu_get(typ, stm)		(_my_percpu()->stm)
#define percpu_ptr(type, stm)		(&_my_percpu()->stm)

#include <kern/processor.h>
#include <kern/kern_types.h>
#include "mips64el/pmap.h"

struct percpu {
	struct processor	processor;
	thread_t		active_thread;
	vm_offset_t		active_stack;
	vm_offset_t		exception_stack;
	pmap_t			current_pmap;
	uint32_t		last_tick;
#if NCPUS > 1
	vm_offset_t		shutdown_stack;
	unsigned int		tlb_online, tlb_request, tlb_ack;
#endif
};

extern struct percpu percpu_array[NCPUS];

void init_percpu(int cpu);

#endif /* _MIPS64EL_PERCPU_ */
