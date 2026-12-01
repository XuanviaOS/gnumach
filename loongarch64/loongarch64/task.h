#ifndef _LOONGARCH64_TASK_H_
#define _LOONGARCH64_TASK_H_

#include <kern/kern_types.h>

typedef struct machine_task {} machine_task_t;

static inline void machine_task_module_init(void) {}
static inline void machine_task_init(task_t task) {}
static inline void machine_task_terminate(task_t task) {}
static inline void machine_task_collect(task_t task) {}

#endif
