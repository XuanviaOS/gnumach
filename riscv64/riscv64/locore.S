#include <mach/machine/asm.h>
#include <riscv64/riscv64asm.h>

       .text
ENTRY(riscv_switch_context)
       beqz a0, 1f
       sd ra, 0(a0)
       sd sp, 8(a0)
       .set context_offset, 16
       .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
       sd \reg, context_offset(a0)
       .set context_offset, context_offset + 8
       .endr
1:     ld ra, 0(a1)
       ld sp, 8(a1)
       .set context_offset, 16
       .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
       ld \reg, context_offset(a1)
       .set context_offset, context_offset + 8
       .endr
       mv a0, a2
       ret
END(riscv_switch_context)

ENTRY(Thread_continue)
       li ra, 0
       jr s1
END(Thread_continue)

ENTRY(call_continuation)
#if NCPUS > 1
       ld t0, PC_ACTIVE_STACK(tp)
#else
       la t0, EXT(percpu_array)
       ld t0, PC_ACTIVE_STACK(t0)
#endif
       li t1, STACK_CONTEXT_OFFSET
       add sp, t0, t1
       li s0, 0
       li ra, 0
       jr a0
END(call_continuation)

#if NCPUS > 1
ENTRY(switch_to_shutdown_context)
       csrci sstatus, 2
       ld t0, PC_ACTIVE_STACK(tp)
       li t1, STACK_CONTEXT_OFFSET
       add t0, t0, t1
       sd ra, 0(t0)
       sd sp, 8(t0)
       .set context_offset, 16
       .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
       sd \reg, context_offset(t0)
       .set context_offset, context_offset + 8
       .endr
       sd zero, TH_SWAP_FUNC(a0)
       mv s0, a1
       mv s1, a2
       ld sp, PC_SHUTDOWN_STACK(tp)
       call EXT(thread_dispatch)
       mv a0, s1
       jalr s0
       unimp
END(switch_to_shutdown_context)
#endif

       .balign 4
ENTRY(riscv_trap_entry)
       csrrw sp, sscratch, sp
       bnez sp, 1f
       csrrw sp, sscratch, sp
       addi sp, sp, -RTF_SIZE
       sd t0, 5*8(sp)
       addi t0, sp, RTF_SIZE
       j 2f
1:     addi sp, sp, -RTF_SIZE
       sd t0, 5*8(sp)
       csrrw t0, sscratch, zero
2:     sd t0, 2*8(sp)
       sd zero, 0(sp)
       sd ra, 1*8(sp)
       .set reg_offset, 3*8
       .irp reg, gp,tp
       sd \reg, reg_offset(sp)
       .set reg_offset, reg_offset + 8
       .endr
       .set reg_offset, 6*8
       .irp reg, t1,t2,s0,s1,a0,a1,a2,a3,a4,a5,a6,a7,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11,t3,t4,t5,t6
       sd \reg, reg_offset(sp)
       .set reg_offset, reg_offset + 8
       .endr
       csrr t0, sepc
       sd t0, RTS_PC(sp)
       li t0, 1 << 18
       csrrc t0, sstatus, t0
       sd t0, RTF_STATUS(sp)
#if NCPUS > 1
       andi t0, t0, 1 << 8
       bnez t0, 3f
       ld tp, RTF_SIZE(sp)
3:
#endif
       .option push
       .option norelax
       la gp, _edata
       .option pop
       mv a0, sp
       csrr a1, scause
       csrr a2, stval
       call EXT(riscv_trap)
       ld t0, RTS_PC(sp)
       csrw sepc, t0
       ld t0, RTF_STATUS(sp)
       csrw sstatus, t0
       j .Lrestore_regs
END(riscv_trap_entry)

ENTRY(riscv_user_return)
#if NCPUS > 1
       addi a1, a1, -16
       sd tp, 0(a1)
#endif
       csrw sscratch, a1
       mv sp, a0
       ld t0, RTS_PC(sp)
       csrw sepc, t0
       li t0, (1 << 18) | (1 << 8)
       csrc sstatus, t0
       li t0, 1 << 5
       csrs sstatus, t0
       fence.i
.Lrestore_regs:
       ld ra, 1*8(sp)
       .set reg_offset, 3*8
       .irp reg, gp,tp,t0,t1,t2,s0,s1,a0,a1,a2,a3,a4,a5,a6,a7,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11,t3,t4,t5,t6
       ld \reg, reg_offset(sp)
       .set reg_offset, reg_offset + 8
       .endr
       ld sp, 2*8(sp)
       sret
END(riscv_user_return)

       .option push
       .option arch, +d
ENTRY(riscv_fpu_save)
       .set reg_offset, 0
       .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
       fsd f\reg, reg_offset(a0)
       .set reg_offset, reg_offset + 8
       .endr
       frcsr t0
       sd t0, RFS_FCSR(a0)
       ret
END(riscv_fpu_save)

ENTRY(riscv_fpu_load)
       .set reg_offset, 0
       .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
       fld f\reg, reg_offset(a0)
       .set reg_offset, reg_offset + 8
       .endr
       ld t0, RFS_FCSR(a0)
       fscsr t0
       ret
END(riscv_fpu_load)
       .option pop

ENTRY(riscv_invoke_trap)
       mv t0, a0
       mv t1, a1
       addi sp, sp, -32
       sd ra, 24(sp)
       ld t2, 8*8(t1)
       sd t2, 0(sp)
       ld t2, 9*8(t1)
       sd t2, 8(sp)
       ld t2, 10*8(t1)
       sd t2, 16(sp)
       .set arg_offset, 0
       .irp reg, a0,a1,a2,a3,a4,a5,a6,a7
       ld \reg, arg_offset(t1)
       .set arg_offset, arg_offset + 8
       .endr
       jalr t0
       ld ra, 24(sp)
       addi sp, sp, 32
       ret
END(riscv_invoke_trap)

ENTRY(copyin)
       mv t0, a0
       j .Lcopy_check
END(copyin)

ENTRY(copyout)
       mv t0, a1
.Lcopy_check:
       beqz a2, .Lcopy_success
       li t1, USER_LIMIT
       bgeu t0, t1, EXT(riscv_copy_fault)
       sub t1, t1, t0
       bltu t1, a2, EXT(riscv_copy_fault)
       li t1, 1 << 18
       csrs sstatus, t1
       .globl EXT(riscv_copy_start)
EXT(riscv_copy_start):
       lbu t0, 0(a0)
       sb t0, 0(a1)
       addi a0, a0, 1
       addi a1, a1, 1
       addi a2, a2, -1
       bnez a2, EXT(riscv_copy_start)
       .globl EXT(riscv_copy_end)
EXT(riscv_copy_end):
       csrc sstatus, t1
.Lcopy_success:
       li a0, 0
       ret
END(copyout)

ENTRY(riscv_copy_fault)
       li a0, 1
       ret
END(riscv_copy_fault)

       .section .note.GNU-stack,"",@progbits
