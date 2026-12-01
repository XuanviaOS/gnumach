#ifndef _MACH_LOONGARCH64_VM_PARAM_H_
#define _MACH_LOONGARCH64_VM_PARAM_H_

#include <mach/machine/vm_types.h>

#define BYTE_SIZE 8
#define PAGE_SHIFT 12
#define VM_MIN_ADDRESS 0UL
#define VM_MAX_ADDRESS 0x8000000000UL

#ifdef KERNEL
#include <loongarch64/vm_param.h>
#endif

#endif
