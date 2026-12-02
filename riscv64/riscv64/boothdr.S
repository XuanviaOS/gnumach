/*
 *  Copyright (C) 2022 Free Software Foundation
 *
 * This program is free software ; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation ; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY ; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with the program ; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <mach/machine/asm.h>

#include <riscv64/riscv64asm.h>
#include <riscv64/riscv64/proc_reg.h>

	/* This section is placed first in the kernel image.  */
	.section .boot.text,"ax"
	.globl	_start
	.type	_start, @function
	.p2align 2
_start:
	.option push
	.option norvc
	j	.Lentry
	nop
	.option pop
	.dword	0x200000
	.dword	_end - _start
	.dword	0
	.word	2
	.word	0
	.dword	0
	.ascii	"RISCV\0\0\0"
	.word	0x05435352
	.word	0
.Lentry:
	/* Enter C with paging and supervisor interrupts disabled.  */
	csrw	satp, zero
	sfence.vma
	csrci	sstatus, 2
	csrw	sie, zero

	/* Initialize the global pointer without linker relaxation.  */
	.option push
	.option norelax
1:	auipc	gp, %pcrel_hi(_edata)
	addi	gp, gp, %pcrel_lo(1b)
	.option pop

	/* Clear uninitialized data before using the bootstrap stack.  */
	la	t0, _edata
	la	t1, _end
2:	bgeu	t0, t1, 3f
	sd	zero, 0(t0)
	addi	t0, t0, 8
	j	2b

	/* Establish an ABI-aligned stack and a clean frame chain.  */
3:	la	sp, boot_stack_top
	andi	sp, sp, -16
	mv	fp, zero

	/* OpenSBI leaves the hart ID in a0 and the DTB address in a1.  */
4:	call	EXT(c_boot_entry)

	/* Load and jump to high address memory.  */
	la	t0, _start_hi_addr
	ld	t0, 0(t0)
	jr	t0

	.balign 8
_start_hi_addr:
	.dword _start_hi
_start_hi:
	/* Reload high address alias of SP.  */
	la	sp, boot_stack_top
	andi	sp, sp, -16
	mv	fp, zero

	/* Reinitialize the global pointer without linker relaxation.  */
	.option push
	.option norelax
5:	auipc	gp, %pcrel_hi(_edata)
	addi	gp, gp, %pcrel_lo(5b)
	.option pop

	call	EXT(pmap_bootstrap_high)
	call	EXT(riscv_boot_high)
	call	EXT(setup_main)

	/* setup_main is not expected to return once bootstrap advances.  */
6:	wfi
	j	6b
	.size	_start, . - _start

#if NCPUS > 1
	.p2align 2
	.globl riscv_secondary_entry
	.type riscv_secondary_entry, @function
riscv_secondary_entry:
	csrci	sstatus, 2
	csrw	sie, zero
	ld	t0, 0(a1)
	ld	t1, 8(a1)
	ld	sp, 16(a1)
	ld	t2, 24(a1)
	ld	a0, 32(a1)
	fence	rw, rw
	csrw	satp, t0
	sfence.vma
	jr	t2
	.size riscv_secondary_entry, . - riscv_secondary_entry
	.globl riscv_secondary_high
	.type riscv_secondary_high, @function
riscv_secondary_high:
	csrw	satp, t1
	sfence.vma
	.option push
	.option norelax
	la	gp, _edata
	.option pop
	mv	fp, zero
	tail	EXT(riscv_secondary_main)
	.size riscv_secondary_high, . - riscv_secondary_high
#endif

	/* Temporary stack used until the VM system allocates kernel stacks.  */
	.section .bss.boot,"aw",@nobits
	.p2align 4
boot_stack:
	.skip	0x4000
boot_stack_top:
