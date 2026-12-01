/*
 * Copyright (c) 2013 Free Software Foundation.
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

#ifndef _KERN_BOOTSTRAP_H_
#define _KERN_BOOTSTRAP_H_

#include <kern/kern_types.h>
#include <kern/boot_script.h>

#if MACH_FDT_BOOT || MACH_MALTA_BOOT
#include <mach/machine/vm_types.h>

struct bootstrap_module {
	phys_addr_t mod_start;
	phys_addr_t mod_end;
};

void bootstrap_exec_modules(struct bootstrap_module *modules,
                            const char *const *commands, unsigned int count);
#ifdef MACH_BOOT_INITRD
extern struct bootstrap_module bootstrap_initrd;
void bootstrap_exec_initrd(void);
#if MACH_FDT_BOOT
void bootstrap_read_fdt_initrd(void);
#endif
#endif
#if MACH_FDT_BOOT
struct dtb_node;
const char *bootstrap_dtb_module(const struct dtb_node *node,
                                 struct bootstrap_module *module);
#endif
void machine_exec_boot_script(void);
int boot_script_ramdisk_create(struct cmd *cmd, char **name);
#endif

void bootstrap_create(void);

#endif /* _KERN_BOOTSTRAP_H_ */
