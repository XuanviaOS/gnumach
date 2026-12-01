#include <mach/machine/asm.h>
#include <mips64el/proc_reg.h>

  .set noreorder
  .section .boot.text,"ax",@progbits
ENTRY(_start)
  li $8, STATUS_BEV | STATUS_KX | STATUS_UX
  mtc0 $8, $CP0_STATUS
  ehb
  mfc0 $10, $CP0_PRID, CP0_EBASE_SEL
  andi $10, $10, EBASE_CPUNUM
  bnez $10, .Lsecondary
  nop
  dla $8, _edata
  dla $9, _end
1:
  sd $0, 0($8)
  daddiu $8, $8, 8
  bne $8, $9, 1b
  nop
  dla $29, .Lboot_stack_top
  move $30, $0
  sll $5, $5, 0
  sll $6, $6, 0
  jal mips_boot
  nop
  jal setup_main
  nop
.Lpark:
  wait
  b .Lpark
  nop
.Lsecondary:
#if NCPUS > 1
  sltiu $8, $10, NCPUS
  beqz $8, .Lpark
  nop
  dla $9, mips_boot_limit
.Lawait:
  lw $8, 0($9)
  sltu $8, $10, $8
  beqz $8, .Lawait
  nop
  sync
  dla $29, mips_boot_stacks
  dsll $8, $10, MIPS_BOOT_STACK_SHIFT
  daddu $29, $29, $8
  move $30, $0
  jal mips_secondary_main
  move $4, $10
#endif
  b .Lpark
  nop
END(_start)

#if NCPUS > 1
  .data
  .balign 4
  .globl mips_boot_limit
mips_boot_limit:
  .word 0
  .bss
  .balign 16
  .globl mips_boot_stacks
mips_boot_stacks:
  .space (NCPUS - 1) << MIPS_BOOT_STACK_SHIFT
#else
  .bss
#endif
  .balign 16
  .space 1 << MIPS_BOOT_STACK_SHIFT
  .globl mips_bsp_stack_top
mips_bsp_stack_top:
.Lboot_stack_top:
  .section .note.GNU-stack,"",@progbits
