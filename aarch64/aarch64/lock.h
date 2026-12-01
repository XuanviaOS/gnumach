/*
 * Copyright (c) 2026 Free Software Foundation.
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

#ifndef _MACHINE_LOCK_H_
#define _MACHINE_LOCK_H_

#define SIMPLE_LOCK_INITIALIZER(lock) {.lock_data = 0}

#if NCPUS > 1
#include <aarch64/smp.h>

#define simple_lock_init(lock) __atomic_store_n(&(lock)->lock_data, 0, __ATOMIC_RELAXED)
#define _simple_lock_try(lock) (!__atomic_exchange_n(&(lock)->lock_data, 1, __ATOMIC_ACQUIRE))
#define _simple_unlock(lock) __atomic_store_n(&(lock)->lock_data, 0, __ATOMIC_RELEASE)
#define _simple_lock(lock) do { \
	__typeof__ (lock) spin_lock = (lock); \
	while (!_simple_lock_try(spin_lock)) \
		while (__atomic_load_n(&spin_lock->lock_data, __ATOMIC_RELAXED)) \
			cpu_pause(); \
} while (0)

static inline void simple_lock_pause(void)
{
	for (unsigned int spin = 0; spin < 100; spin++)
		cpu_pause();
}
#endif

#endif /* _MACHINE_LOCK_H_ */
