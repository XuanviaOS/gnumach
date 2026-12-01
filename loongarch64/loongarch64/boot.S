#include <mach/machine/asm.h>
#include <loongarch64/proc_reg.h>

  .section .boot.text,"ax",@progbits
ENTRY(_start)
  li.d $t0, CRMD_DA
  csrwr $t0, CSR_CRMD
  li.d $t0, 0x9000000000000011
  csrwr $t0, CSR_DMW0
  li.d $t0, 0x8000000000000001
  csrwr $t0, CSR_DMW1
  la.local $t0, .Lcached_entry
  li.d $t1, 0x9000000000000000
  or $t0, $t0, $t1
  jr $t0
.Lcached_entry:
  li.d $t0, CRMD_PG
  csrwr $t0, CSR_CRMD
  csrwr $zero, CSR_ECFG
  csrwr $zero, CSR_EUEN
  la.local $t0, _edata
  la.local $t1, _end
.Lzero_bss:
  beq $t0, $t1, .Lboot_stack
  st.d $zero, $t0, 0
  addi.d $t0, $t0, 8
  b .Lzero_bss
.Lboot_stack:
  la.local $sp, .Lboot_stack_top
  move $fp, $zero
  bl loongarch_boot
  bl setup_main
.Lstop:
  idle 0
  b .Lstop
END(_start)

#if NCPUS > 1
ENTRY(loongarch_secondary_entry)
  li.d $t0, CRMD_DA
  csrwr $t0, CSR_CRMD
  li.d $t0, 0x9000000000000011
  csrwr $t0, CSR_DMW0
  li.d $t0, 0x8000000000000001
  csrwr $t0, CSR_DMW1
  la.local $t0, .Lsecondary_cached
  li.d $t1, 0x9000000000000000
  or $t0, $t0, $t1
  jr $t0
.Lsecondary_cached:
  li.d $t0, CRMD_PG
  csrwr $t0, CSR_CRMD
  csrwr $zero, CSR_ECFG
  csrwr $zero, CSR_EUEN
  csrwr $zero, CSR_PERCPU
  li.d $t0, 0x1028
  iocsrrd.d $sp, $t0
  li.d $t0, 0x1030
  iocsrrd.d $a0, $t0
  dbar 0
  move $fp, $zero
  bl loongarch_secondary_main
  break 0
END(loongarch_secondary_entry)
#endif

  .bss
  .balign 16
  .space 16384
.Lboot_stack_top:
  .section .note.GNU-stack,"",@progbits
