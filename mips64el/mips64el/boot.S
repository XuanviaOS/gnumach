#include <mach/machine/asm.h>
#include <mips64el/proc_reg.h>

  .set noreorder
  .section .boot.text,"ax",@progbits
ENTRY(_start)
  li $8, STATUS_BEV | STATUS_KX | STATUS_UX
  mtc0 $8, $CP0_STATUS
  ehb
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
2:
  wait
  b 2b
  nop
END(_start)

  .bss
  .balign 16
  .space 16384
.Lboot_stack_top:
  .section .note.GNU-stack,"",@progbits
