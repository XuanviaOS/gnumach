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

#include "mips64el/percpu.h"

struct percpu percpu_array[NCPUS];
#if NCPUS > 1
struct percpu *mips_percpu_ptrs[NCPUS];
#endif

void init_percpu(int cpu)
{
#if NCPUS > 1
	mips_percpu_ptrs[cpu] = &percpu_array[cpu];
#endif
	assert(cpu == cpu_number());
}
