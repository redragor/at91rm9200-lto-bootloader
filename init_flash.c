//*----------------------------------------------------------------------------
//* ATMEL Microcontroller Software Support  -  ROUSSET  -
//*----------------------------------------------------------------------------
//* File Name           : init_flash.c
//* Object              : Low level initialisations written in C
//*----------------------------------------------------------------------------

#define AT91RM9200              1

#include "AT91RM9200.h"
#include "lib_AT91RM9200.h"

#define BASE_EBI_CS0_ADDRESS	0x10000000	
#define BASE_EBI_CS1_ADDRESS	0x20000000	

void AT91F_DBGU_Printk(char *buffer)
{
	while(*buffer != '\0') {
		while (!AT91F_US_TxReady((AT91PS_USART)AT91C_BASE_DBGU));
		AT91F_US_PutChar((AT91PS_USART)AT91C_BASE_DBGU, *buffer++);
	}
}

void AT91F_InitFlash(void)
{
	AT91C_BASE_MC->MC_PUIA[0] = AT91C_MC_PROT_PNAUNA;
	AT91C_BASE_MC->MC_PUP = 0;
	AT91C_BASE_MC->MC_PUER = 0;	

	AT91C_BASE_EBI->EBI_CSA |= AT91C_EBI_CS0A_SMC;
	AT91C_BASE_EBI->EBI_CFGR = (AT91C_EBI_DBPUC & 0x00) | (AT91C_EBI_EBSEN & 0x00);

	AT91C_BASE_SMC2->SMC2_CSR[0] = (AT91C_SMC2_NWS & 0x4) | AT91C_SMC2_WSEN
									| (AT91C_SMC2_TDF & 0x200) | AT91C_SMC2_BAT | AT91C_SMC2_DBW_16;
}

// RESTORED: Moved back into init_flash.c to satisfy linker global maps
void AT91F_InitSDRAM(void)
{
	int 	i;
	int 	*pSDRAM = (int *)BASE_EBI_CS1_ADDRESS;

	AT91F_SDRC_CfgPIO();
	
	AT91C_BASE_EBI->EBI_CSA |= AT91C_EBI_CS1A;
	AT91C_BASE_EBI->EBI_CFGR = (AT91C_EBI_DBPUC & 0x00) | (AT91C_EBI_EBSEN & 0x00);

	// CORRECTED VALUES (2026-07-14): confirmed via Ghidra decompilation of
	// AppLoader's own low-level init (FUN_20200874 in the real firmware).
	// AppLoader redundantly re-configures the SDRC itself while executing
	// FROM this same SDRAM. If our own SDRC_CR here doesn't EXACTLY match
	// what AppLoader applies, that re-configuration is a live, mid-execution
	// change to how logical addresses map to physical SDRAM cells -- most
	// critically the NC (column address width) field, which we had
	// configured as 9 bits (AT91C_SDRC_NC_9) while AppLoader expects 8 bits.
	// The instant AppLoader's own SDRC_CR write takes effect, every
	// subsequent access (including the CPU's own next instruction fetch)
	// is decoded under the NEW mapping, while the code currently executing
	// was written into physical cells under the OLD mapping -- causing an
	// immediate, deterministic-but-nonsensical scramble. Matching these
	// values exactly makes AppLoader's own reconfiguration a harmless no-op.
	//
	// Original (WRONG) line, kept for reference:
	//   AT91C_BASE_SDRC->SDRC_CR = AT91C_SDRC_NC_9 | AT91C_SDRC_NR_12 | AT91C_SDRC_NB_4_BANKS | AT91C_SDRC_CAS_2
	//                              | 0x100 | 0x4000 | 0x8000 | 0x880000 | 0x21000000;
	AT91C_BASE_SDRC->SDRC_CR = 0x29912954;

	AT91C_BASE_SDRC->SDRC_MR = AT91C_SDRC_MODE_PRCGALL_CMD;
	*pSDRAM = 0;

	AT91C_BASE_SDRC->SDRC_MR = AT91C_SDRC_MODE_RFSH_CMD;
	for(i=0;i<8;i++) *pSDRAM = 0;

	AT91C_BASE_SDRC->SDRC_MR = AT91C_SDRC_MODE_LMR_CMD;
	*(pSDRAM+0x80) = 0;

	// Original (WRONG) line, kept for reference:
	//   AT91C_BASE_SDRC->SDRC_TR = (AT91C_SDRC_COUNT & 0x2E0);
	AT91C_BASE_SDRC->SDRC_TR = 0x396;
	*pSDRAM = 0;

	AT91C_BASE_SDRC->SDRC_MR = AT91C_SDRC_MODE_NORMAL_CMD;
	*pSDRAM = 0;
}

void AT91F_LowLevelInit(void)
{
	// 1. Configure parallel storage wait states
	AT91F_InitFlash();

	// 2. Open serial transmission lines
	AT91F_DBGU_CfgPIO();
}