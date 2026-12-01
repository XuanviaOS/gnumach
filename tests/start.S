/*
 *  Copyright (C) 2024 Free Software Foundation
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

        .global _start
_start:
#ifdef __i386__
        pushl   %esp
        call    c_start
#endif /* __i386__ */
#ifdef __x86_64__
        movq    %rsp,%rdi
        callq   c_start
#endif /* __x86_64__ */
#ifdef __aarch64__
        /*
         * Kernel hands us argc/argv/envp on the stack (sysv-style);
         * pass sp through x0 as c_start's first argument (per AAPCS).
         * bl rather than a tail-call keeps the saved-LR contract
         * intact in case anything unwinds.
         */
        mov     x0, sp
        bl      c_start
#endif /* __aarch64__ */
#if defined(__riscv) && __riscv_xlen == 64
        .option push
        .option norelax
        la gp, __global_pointer$
        .option pop
        mv a0, sp
        call c_start
#endif
#ifdef __loongarch64
        move $a0, $sp
        bl c_start
#endif
#ifdef __mips64
        .set noreorder
        jal c_start
        move $4, $29
#endif

	.section .note.GNU-stack,"",%progbits
