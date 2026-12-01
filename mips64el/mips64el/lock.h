#ifndef _MIPS64EL_LOCK_H_
#define _MIPS64EL_LOCK_H_

#if NCPUS > 1
#include <mips64el/smp.h>

#define SIMPLE_LOCK_INITIALIZER(lock) {.lock_data = 0}
#define simple_lock_init(lock) __atomic_store_n(&(lock)->lock_data, 0, __ATOMIC_RELAXED)
#define _simple_lock_try(lock) (!__atomic_exchange_n(&(lock)->lock_data, 1, __ATOMIC_ACQUIRE))
#define _simple_unlock(lock) __atomic_store_n(&(lock)->lock_data, 0, __ATOMIC_RELEASE)
#define _simple_lock(lock) do { \
  __typeof__(lock) spin_lock = (lock); \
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

#endif
