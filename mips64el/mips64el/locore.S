#include <mach/machine/asm.h>
#include <mips64el/mips64elasm.h>
#include <mips64el/proc_reg.h>

  .set noreorder
  .macro current_percpu dest, scratch
#if NCPUS > 1
  mfc0 \dest, $CP0_PRID, CP0_EBASE_SEL
  andi \dest, \dest, EBASE_CPUNUM
  dsll \dest, \dest, 3
  dla \scratch, mips_percpu_ptrs
  daddu \dest, \dest, \scratch
  ld \dest, 0(\dest)
#else
  dla \dest, percpu_array
#endif
  .endm
  .section .exception,"ax",@progbits
  .macro exception_vector offset
  .org \offset
  dla $26, mips_trap_entry
  jr $26
  nop
  .endm
  exception_vector 0x000
  exception_vector 0x080
  exception_vector 0x100
  exception_vector 0x180
  exception_vector 0x200

  .text
ENTRY(mips_switch_context)
  beqz $4, .Lload_context
  nop
  sd $31, 0($4)
  sd $29, 8($4)
  .set offset, 16
  .irp reg, 16,17,18,19,20,21,22,23,28,30
  sd $\reg, offset($4)
  .set offset, offset + 8
  .endr
.Lload_context:
  ld $31, 0($5)
  ld $29, 8($5)
  .set offset, 16
  .irp reg, 16,17,18,19,20,21,22,23,28,30
  ld $\reg, offset($5)
  .set offset, offset + 8
  .endr
  jr $31
  move $2, $6
END(mips_switch_context)

ENTRY(Thread_continue)
  move $4, $2
  move $25, $16
  jr $25
  move $31, $0
END(Thread_continue)

ENTRY(call_continuation)
  current_percpu $8, $9
  ld $8, PC_ACTIVE_STACK($8)
  daddiu $29, $8, STACK_CONTEXT_OFFSET
  move $30, $0
  move $25, $4
  jr $25
  move $31, $0
END(call_continuation)

#if NCPUS > 1
ENTRY(switch_to_shutdown_context)
  di
  ehb
  ld $8, TH_KERNEL_STACK($4)
  daddiu $8, $8, STACK_CONTEXT_OFFSET
  sd $31, 0($8)
  sd $29, 8($8)
  .set shutdown_offset, 16
  .irp reg, 16,17,18,19,20,21,22,23,28,30
  sd $\reg, shutdown_offset($8)
  .set shutdown_offset, shutdown_offset + 8
  .endr
  sd $0, TH_SWAP_FUNC($4)
  move $16, $5
  move $17, $6
  current_percpu $8, $9
  ld $29, PC_SHUTDOWN_STACK($8)
  jal thread_dispatch
  nop
  jalr $16
  move $4, $17
  break 0
END(switch_to_shutdown_context)
#endif

ENTRY(mips_trap_entry)
  move $27, $29
  mfc0 $26, $CP0_STATUS
  andi $26, $26, STATUS_KSU_MASK
  beqz $26, .Lsave_frame
  nop
  current_percpu $26, $29
  ld $29, PC_EXCEPTION_STACK($26)
.Lsave_frame:
  daddiu $29, $29, -MTF_SIZE
  .set offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,0,0,28,27,30,31
  sd $\reg, offset($29)
  .set offset, offset + 8
  .endr
  mflo $8
  mfhi $9
  dmfc0 $10, $CP0_EPC
  mfc0 $11, $CP0_STATUS
  sd $8, MTS_LO($29)
  sd $9, MTS_HI($29)
  sd $10, MTS_PC($29)
  sd $11, MTF_STATUS($29)
  mfc0 $5, $CP0_CAUSE
  dmfc0 $6, $CP0_BADVADDR
  li $12, ~(STATUS_KSU_MASK | STATUS_IE | STATUS_EXL)
  and $12, $12, $11
  mtc0 $12, $CP0_STATUS
  ehb
  jal mips_trap
  move $4, $29
  ld $26, MTF_STATUS($29)
  b .Lrestore_registers
  nop
END(mips_trap_entry)

ENTRY(mips_user_return)
  current_percpu $26, $8
  sd $5, PC_EXCEPTION_STACK($26)
  move $29, $4
  li $26, STATUS_IM7 | STATUS_KX | STATUS_UX | STATUS_USER | STATUS_EXL | STATUS_IE
  or $26, $26, $6
.Lrestore_registers:
  mtc0 $26, $CP0_STATUS
  ld $26, MTS_PC($29)
  dmtc0 $26, $CP0_EPC
  ld $26, MTS_LO($29)
  mtlo $26
  ld $26, MTS_HI($29)
  mthi $26
  .set offset, 8
  .irp reg, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,0,0,28,0,30,31
  .if \reg
  ld $\reg, offset($29)
  .endif
  .set offset, offset + 8
  .endr
  ld $29, 29*8($29)
  ehb
  eret
END(mips_user_return)

  .set push
  .set hardfloat
ENTRY(mips_fpu_save)
  cfc1 $8, $31
  ctc1 $0, $31
  sw $8, MFS_FCSR($4)
  .set offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  sdc1 $f\reg, offset($4)
  .set offset, offset + 8
  .endr
  jr $31
  nop
END(mips_fpu_save)

ENTRY(mips_fpu_load)
  .set offset, 0
  .irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
  ldc1 $f\reg, offset($4)
  .set offset, offset + 8
  .endr
  lw $8, MFS_FCSR($4)
  ctc1 $8, $31
  jr $31
  nop
END(mips_fpu_load)
  .set pop

ENTRY(mips_invoke_trap)
  move $25, $4
  move $12, $5
  daddiu $29, $29, -32
  sd $31, 24($29)
  ld $13, 8*8($12)
  ld $14, 9*8($12)
  ld $15, 10*8($12)
  sd $13, 0($29)
  sd $14, 8($29)
  sd $15, 16($29)
  .set offset, 0
  .irp reg, 4,5,6,7,8,9,10,11
  ld $\reg, offset($12)
  .set offset, offset + 8
  .endr
  jalr $25
  nop
  ld $31, 24($29)
  jr $31
  daddiu $29, $29, 32
END(mips_invoke_trap)

ENTRY(copyin)
  b .Lcopy_check
  move $8, $4
END(copyin)

ENTRY(copyout)
  move $8, $5
.Lcopy_check:
  dli $9, USER_LIMIT
  beqz $6, .Lcopy_success
  sltu $10, $8, $9
  beqz $10, mips_copy_fault
  dsubu $9, $9, $8
  sltu $10, $9, $6
  bnez $10, mips_copy_fault
  nop
  .globl mips_copy_start
mips_copy_start:
  lbu $8, 0($4)
  sb $8, 0($5)
  daddiu $4, $4, 1
  daddiu $6, $6, -1
  bnez $6, mips_copy_start
  daddiu $5, $5, 1
  .globl mips_copy_end
mips_copy_end:
.Lcopy_success:
  jr $31
  move $2, $0
END(copyout)

ENTRY(mips_copy_fault)
  jr $31
  li $2, 1
END(mips_copy_fault)

  .section .note.GNU-stack,"",@progbits
