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

#ifndef _LOONGARCH64_PERCPU_
#define _LOONGARCH64_PERCPU_


struct percpu;

#if NCPUS > 1
#include <loongarch64/proc_reg.h>
#define _my_percpu()                   ((struct percpu *)csr_read(CSR_PERCPU))
#else
#define _my_percpu()			(&percpu_array[0])
#endif

#define percpu_assign(stm, val)		_my_percpu()->stm = (val)
#define percpu_get(typ, stm)		(_my_percpu()->stm)
#define percpu_ptr(type, stm)		(&_my_percpu()->stm)

#include <kern/processor.h>
#include <kern/kern_types.h>
#include "loongarch64/pmap.h"

struct percpu {
	struct processor	processor;
	thread_t		active_thread;
	vm_offset_t		active_stack;
	uint64_t		last_tick;
	thread_t		fpu_owner;
#if NCPUS > 1
	unsigned int		slot;
	unsigned int		tlb_online;
	unsigned int		tlb_request;
	unsigned int		tlb_ack;
	vm_offset_t		shutdown_stack;
#endif
};

extern struct percpu percpu_array[NCPUS];

void init_percpu(int cpu);

#endif /* _LOONGARCH64_PERCPU_ */
