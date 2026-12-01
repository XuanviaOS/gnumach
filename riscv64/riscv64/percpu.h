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

#ifndef _RISCV64_PERCPU_
#define _RISCV64_PERCPU_


struct percpu;

#if NCPUS > 1
static inline struct percpu *_my_percpu(void)
{
	struct percpu *cpu;
	asm("mv %0, tp" : "=r"(cpu));
	return cpu;
}
#else
#define _my_percpu()			(&percpu_array[0])
#endif

#define percpu_assign(stm, val)		_my_percpu()->stm = (val)
#define percpu_get(typ, stm)		(_my_percpu()->stm)
#define percpu_ptr(type, stm)		(&_my_percpu()->stm)

#include <kern/processor.h>
#include <kern/kern_types.h>
#include "riscv64/pmap.h"

struct percpu {
	struct processor	processor;
	thread_t		active_thread;
	vm_offset_t		active_stack;
	uint64_t		last_tick;
	thread_t		fpu_owner;
#if NCPUS > 1
	int			slot;
	vm_offset_t		shutdown_stack;
#endif
};

extern struct percpu percpu_array[NCPUS];

void init_percpu(int cpu);

#endif /* _RISCV64_PERCPU_ */
