#include <mach/machine/asm.h>
#include <loongarch64/loongarch64asm.h>
#include <loongarch64/proc_reg.h>

  .text
ENTRY(loongarch_switch_context)
  beqz $a0, .Lload_context
  st.d $ra, $a0, 0
  st.d $sp, $a0, 8
  .set context_offset, 16
  .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,fp
  st.d $\reg, $a0, context_offset
  .set context_offset, context_offset + 8
  .endr
.Lload_context:
  ld.d $ra, $a1, 0
  ld.d $sp, $a1, 8
  .set context_offset, 16
  .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,fp
  ld.d $\reg, $a1, context_offset
  .set context_offset, context_offset + 8
  .endr
  move $a0, $a2
  jr $ra
END(loongarch_switch_context)

ENTRY(Thread_continue)
  move $ra, $zero
  jr $s0
END(Thread_continue)

ENTRY(call_continuation)
#if NCPUS > 1
  csrrd $t0, CSR_PERCPU
#else
  la.local $t0, percpu_array
#endif
  ld.d $t0, $t0, PC_ACTIVE_STACK
  li.d $t1, STACK_CONTEXT_OFFSET
  add.d $sp, $t0, $t1
  move $fp, $zero
  move $ra, $zero
  jr $a0
END(call_continuation)

#if NCPUS > 1
ENTRY(switch_to_shutdown_context)
  li.d $t0, CRMD_IE
  csrxchg $zero, $t0, CSR_CRMD
  ld.d $t0, $a0, TH_KERNEL_STACK
  li.d $t1, STACK_CONTEXT_OFFSET
  add.d $t0, $t0, $t1
  st.d $ra, $t0, 0
  st.d $sp, $t0, 8
  .set shutdown_offset, 16
  .irp reg, s0,s1,s2,s3,s4,s5,s6,s7,s8,fp
  st.d $\reg, $t0, shutdown_offset
  .set shutdown_offset, shutdown_offset + 8
  .endr
  st.d $zero, $a0, TH_SWAP_FUNC
  move $s0, $a1
  move $s1, $a2
  csrrd $t0, CSR_PERCPU
  ld.d $sp, $t0, PC_SHUTDOWN_STACK
  bl thread_dispatch
  move $a0, $s1
  jirl $ra, $s0, 0
  break 0
END(switch_to_shutdown_context)
#endif

  .balign 4096
ENTRY(loongarch_tlb_refill)
  csrwr $t0, CSR_TLBRSAVE
  csrrd $t0, CSR_PGD
  lddir $t0, $t0, 2
  beqz $t0, .Lempty_pair
  lddir $t0, $t0, 1
  beqz $t0, .Lempty_pair
  ldpte $t0, 0
  ldpte $t0, 1
  b .Lfill_pair
.Lempty_pair:
  csrwr $zero, CSR_TLBRELO0
  csrwr $zero, CSR_TLBRELO1
.Lfill_pair:
  tlbfill
  csrrd $t0, CSR_TLBRSAVE
  ertn
END(loongarch_tlb_refill)

  .balign 4096
ENTRY(loongarch_trap_entry)
  csrwr $t0, CSR_TRAP_SAVE
  csrrd $t0, CSR_PRMD
  andi $t0, $t0, PRMD_PPLV
  beqz $t0, .Lexception_stack
  csrwr $sp, CSR_USER_SP
  csrrd $sp, CSR_KERNEL_SP
  b .Lsave_frame
.Lexception_stack:
  csrwr $sp, CSR_USER_SP
  csrrd $sp, CSR_USER_SP
.Lsave_frame:
  addi.d $sp, $sp, -LTF_SIZE
  .set reg_offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  st.d $r\reg, $sp, reg_offset
  .set reg_offset, reg_offset + 8
  .endr
  csrrd $t0, CSR_TRAP_SAVE
  st.d $t0, $sp, 12*8
  csrrd $t0, CSR_USER_SP
  st.d $t0, $sp, 3*8
  csrrd $t0, CSR_ERA
  st.d $t0, $sp, LTS_PC
  csrrd $t0, CSR_PRMD
  st.d $t0, $sp, LTF_STATUS
  move $a0, $sp
  csrrd $a1, CSR_ESTAT
  csrrd $a2, CSR_BADV
  bl loongarch_trap
  ld.d $t0, $sp, LTF_STATUS
  csrwr $t0, CSR_PRMD
  b .Lrestore_regs
END(loongarch_trap_entry)

ENTRY(loongarch_user_return)
  csrwr $a1, CSR_KERNEL_SP
  move $sp, $a0
  li.d $t0, PRMD_PPLV | PRMD_PIE
  csrwr $t0, CSR_PRMD
  ibar 0
.Lrestore_regs:
  ld.d $t0, $sp, LTS_PC
  csrwr $t0, CSR_ERA
  ld.d $ra, $sp, 8
  ld.d $tp, $sp, 16
  .set reg_offset, 4*8
  .irp reg, 4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  ld.d $r\reg, $sp, reg_offset
  .set reg_offset, reg_offset + 8
  .endr
  ld.d $sp, $sp, 3*8
  ertn
END(loongarch_user_return)

ENTRY(loongarch_fpu_save)
  .set reg_offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  fst.d $f\reg, $a0, reg_offset
  .set reg_offset, reg_offset + 8
  .endr
  move $t1, $zero
  .irp reg, 0,1,2,3,4,5,6,7
  movcf2gr $t0, $fcc\reg
  bstrins.d $t1, $t0, \reg, \reg
  .endr
  st.d $t1, $a0, LFS_FCC
  movfcsr2gr $t0, $fcsr0
  st.d $t0, $a0, LFS_FCSR
  jr $ra
END(loongarch_fpu_save)

ENTRY(loongarch_fpu_load)
  .set reg_offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  fld.d $f\reg, $a0, reg_offset
  .set reg_offset, reg_offset + 8
  .endr
  ld.d $t1, $a0, LFS_FCC
  .irp reg, 0,1,2,3,4,5,6,7
  bstrpick.d $t0, $t1, \reg, \reg
  movgr2cf $fcc\reg, $t0
  .endr
  ld.d $t0, $a0, LFS_FCSR
  movgr2fcsr $fcsr0, $t0
  jr $ra
END(loongarch_fpu_load)

ENTRY(loongarch_invoke_trap)
  move $t0, $a0
  move $t1, $a1
  addi.d $sp, $sp, -32
  st.d $ra, $sp, 24
  ld.d $t2, $t1, 8*8
  st.d $t2, $sp, 0
  ld.d $t2, $t1, 9*8
  st.d $t2, $sp, 8
  ld.d $t2, $t1, 10*8
  st.d $t2, $sp, 16
  .set arg_offset, 0
  .irp reg, a0,a1,a2,a3,a4,a5,a6,a7
  ld.d $\reg, $t1, arg_offset
  .set arg_offset, arg_offset + 8
  .endr
  jirl $ra, $t0, 0
  ld.d $ra, $sp, 24
  addi.d $sp, $sp, 32
  jr $ra
END(loongarch_invoke_trap)

ENTRY(copyin)
  move $t0, $a0
  b .Lcopy_check
END(copyin)

ENTRY(copyout)
  move $t0, $a1
.Lcopy_check:
  beqz $a2, .Lcopy_success
  li.d $t1, USER_LIMIT
  bgeu $t0, $t1, loongarch_copy_fault
  sub.d $t1, $t1, $t0
  bltu $t1, $a2, loongarch_copy_fault
  .globl loongarch_copy_start
loongarch_copy_start:
  ld.bu $t0, $a0, 0
  st.b $t0, $a1, 0
  addi.d $a0, $a0, 1
  addi.d $a1, $a1, 1
  addi.d $a2, $a2, -1
  bnez $a2, loongarch_copy_start
  .globl loongarch_copy_end
loongarch_copy_end:
.Lcopy_success:
  move $a0, $zero
  jr $ra
END(copyout)

ENTRY(loongarch_copy_fault)
  li.d $a0, 1
  jr $ra
END(loongarch_copy_fault)

  .section .note.GNU-stack,"",@progbits
