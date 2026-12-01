#ifndef _MIPS64EL_PROC_REG_H_
#define _MIPS64EL_PROC_REG_H_

#define CP0_INDEX 0
#define CP0_ENTRYLO0 2
#define CP0_ENTRYLO1 3
#define CP0_PAGEMASK 5
#define CP0_WIRED 6
#define CP0_HWRENA 7
#define CP0_BADVADDR 8
#define CP0_COUNT 9
#define CP0_ENTRYHI 10
#define CP0_COMPARE 11
#define CP0_STATUS 12
#define CP0_CAUSE 13
#define CP0_EPC 14
#define CP0_PRID 15
#define CP0_CONFIG 16
#define CP0_EBASE_SEL 1
#define EBASE_CPUNUM 0x3ff

#define MIPS_BOOT_STACK_SHIFT 14

#define CP0_CONTEXT 4
#define CP0_USERLOCAL_SEL 2
#define CONFIG_MORE (1UL << 31)
#define CONFIG1_FPU 1
#define CONFIG3_USERLOCAL (1UL << 13)
#define HWRENA_SYNCI_STEP (1 << 1)
#define HWRENA_USERLOCAL (1 << 29)

#define STATUS_IE 0x1
#define STATUS_EXL 0x2
#define STATUS_KSU_MASK 0x18
#define STATUS_USER 0x10
#define STATUS_UX 0x20
#define STATUS_KX 0x80
#define STATUS_IM7 0x8000
#define STATUS_BEV 0x400000
#define STATUS_FR 0x04000000
#define STATUS_CU1 0x20000000

#define CAUSE_BD 0x80000000
#define CAUSE_TI 0x40000000
#define CAUSE_EXCCODE(cause) (((cause) >> 2) & 31)
#define FCSR_CAUSE_MASK 0x0003f000U
#define FCSR_UNIMPLEMENTED 0x00020000U
#define FCSR_ENABLE_MASK 0x00000f80U
#define FCSR_RESERVED 0x00700000U

#ifndef __ASSEMBLER__
#define cp0_read_sel(reg, sel) ({ \
  unsigned long data; \
  asm volatile ("dmfc0 %0, $%1, %2" : "=r"(data) : "i"(reg), "i"(sel)); \
  data; \
})
#define cp0_write_sel(reg, sel, data) do { \
  asm volatile ("dmtc0 %0, $%1, %2; ehb" :: "r"((unsigned long)(data)), \
                "i"(reg), "i"(sel) : "memory"); \
} while (0)
#define cp0_read(reg) cp0_read_sel(reg, 0)
#define cp0_write(reg, data) cp0_write_sel(reg, 0, data)

static inline unsigned int
mips_fcsr_pending(unsigned int fcsr)
{
  unsigned int enabled = ((fcsr & FCSR_ENABLE_MASK) << 5) | FCSR_UNIMPLEMENTED;

  return fcsr & enabled & FCSR_CAUSE_MASK;
}
#endif

#endif
