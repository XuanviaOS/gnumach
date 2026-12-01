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

#ifndef _LOONGARCH64_MP_DESC_H_
#define _LOONGARCH64_MP_DESC_H_

#if NCPUS > 1
#include <kern/processor.h>
void start_other_cpus(void);
void init_ast_check(const processor_t processor);
void cause_ast_check(const processor_t processor);
kern_return_t cpu_control(int cpu, const int *info, unsigned int count);
#endif

#endif /* _LOONGARCH64_MP_DESC_H_ */
