#ifndef _LOONGARCH64_PROC_REG_H_
#define _LOONGARCH64_PROC_REG_H_

#define CSR_CRMD 0x0
#define CSR_PRMD 0x1
#define CSR_EUEN 0x2
#define CSR_ECFG 0x4
#define CSR_ESTAT 0x5
#define CSR_ERA 0x6
#define CSR_BADV 0x7
#define CSR_EENTRY 0xc
#define CSR_TLBIDX 0x10
#define CSR_ASID 0x18
#define CSR_PGDL 0x19
#define CSR_PGDH 0x1a
#define CSR_PGD 0x1b
#define CSR_PWCL 0x1c
#define CSR_PWCH 0x1d
#define CSR_STLBPS 0x1e
#define CSR_CPUID 0x20
#define CSR_USER_SP 0x30
#define CSR_KERNEL_SP 0x31
#define CSR_TRAP_SAVE 0x32
#define CSR_PERCPU 0x33
#define CSR_TCFG 0x41
#define CSR_TICLR 0x44
#define CSR_TLBRENTRY 0x88
#define CSR_TLBRSAVE 0x8b
#define CSR_TLBRELO0 0x8c
#define CSR_TLBRELO1 0x8d
#define CSR_TLBREHI 0x8e
#define CSR_DMW0 0x180
#define CSR_DMW1 0x181

#define CRMD_IE 4
#define CRMD_DA 8
#define CRMD_PG 16
#define PRMD_PPLV 3
#define PRMD_PIE 4
#define EUEN_FPE 1
#define CPUCFG2_FP 1
#define CPUCFG2_FPDP 4
#define FCSR_WRITABLE 0x1f1f031fUL
#define LOONGARCH_TIMER_IRQ (1 << 11)
#define LOONGARCH_IPI_IRQ (1 << 12)

#ifndef __ASSEMBLER__
#define csr_read(reg) ({ \
  unsigned long value; \
  asm volatile ("csrrd %0, %1" : "=r"(value) : "i"(reg)); \
  value; \
})
#define csr_write(reg, value) do { \
  unsigned long data = (value); \
  asm volatile ("csrwr %0, %1" : "+r"(data) : "i"(reg) : "memory"); \
} while (0)
#define csr_change(reg, mask, value) ({ \
  unsigned long data = (value); \
  asm volatile ("csrxchg %0, %1, %2" : "+r"(data) : "r"((unsigned long)(mask)), \
                "i"(reg) : "memory"); \
  data; \
})

static inline void
loongarch_tlb_flush(void)
{
  asm volatile ("dbar 0; invtlb 0, $zero, $zero" ::: "memory");
}

static inline void
loongarch_tlb_flush_addr(unsigned long address)
{
  asm volatile ("dbar 0; invtlb 6, $zero, %0" :: "r"(address) : "memory");
}
#endif

#endif
