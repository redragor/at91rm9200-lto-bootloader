//*----------------------------------------------------------------------------
//* Overland / IBM Production Bootloader (Final - Clean Jump & 33-Byte Skip)
//*----------------------------------------------------------------------------
#include "AT91RM9200.h"
#include "lib_AT91RM9200.h"
#include "deflate_scan.h"

#define PAGE_SIZE_AT45DB            528
#define START_PAGE_APP              95
#define END_PAGE_APP                3500
#define SDRAM_TARGET_ADDRESS        0x20200000

// Known payload length of BL_2_4_R_6_20_3_60e.fbi after the 33-byte header,
// so the checksum covers exactly the same range as the independently
// computed Python reference (0x0C4011EC), instead of the full fixed
// page-95..page-3500 copy range, which includes leftover tail data from
// whatever was previously stored past the actual file's end.
#define CHECKSUM_BYTE_LIMIT         1587075u

// Real answer, confirmed via binwalk and direct decompression: the
// genuine "Compressed Application Image" data does NOT live at payload
// offset 0x10000 in the static file at all -- it lives in a small
// window around payload offset 0x97E0-0x97E4 (varies slightly by
// firmware build), where a valid zlib stream (header bytes 0x78 0x9C or
// similar) decompresses to the real, multi-megabyte OS image. Something
// (almost certainly AppLoader's own ROM DataFlash service call,
// FUN_2020028c) is supposed to relocate this into place before
// decompression reads it from 0x20210000 -- but that call isn't
// succeeding in our environment. We do the relocation ourselves instead.
//
// Both the exact byte OFFSET and LENGTH of the real stream shift between
// firmware builds (different AppLoader binary sizes, code changes
// between releases) -- deflate_scan.c/.h finds both automatically at
// runtime by locating the zlib header and walking the DEFLATE block
// structure to find exactly where it ends, with no per-firmware
// constants needed at all. The same compiled bootloader works with any
// compatible firmware file.
//
// The source and destination ranges OVERLAP (destination sits ahead of
// source), so relocation must be a safe backward copy, not a naive memcpy.
#define ZLIB_HEADER_SEARCH_START    0x9000
#define ZLIB_HEADER_SEARCH_END      0xA000

#define APP_SIZE_FIELD_OFFSET      0x10000
#define REAL_STREAM_DST_OFFSET     0x10004     // +4: leave room for the size field at +0x10000

// AppLoader's own low-level init (FUN_20200874) writes this constant to
// SDRC_TR, computed assuming a true 60MHz MCK (0x396 = 918 cycles, giving
// a real refresh interval of ~15.3us -- the standard JEDEC value). Our
// actual clock appears to be running closer to 48MHz (estimated from the
// DBGU baud-rate mismatch: AppLoader's fixed baud divisor produces
// ~90909 baud instead of the intended 115200). Kept as a harmless safety
// net even though it turned out not to be the root cause of the -3 error.
#define APP_SDRC_TR_OFFSET         0x978
#define APP_SDRC_TR_SAFE_VALUE     0x100u   // ~256 cycles: refresh much more often than needed

extern void AT91F_DBGU_Printk(char *buffer);
void ExecutionPipeline_BootApplication(void);   // defined below; forward-declared for WaitForKeyOrAutoboot
static void PrintHexWord(unsigned int w);       // defined below; forward-declared for RelocateRealCompressedImage
extern void AT91F_InitSDRAM(void);
extern void JumpToApplication(void);   // implemented in boot_jump.s

unsigned int g_loadChecksum = 0;      // live checksum accumulated during the SDRAM copy loop
unsigned int g_loadedByteCount = 0;   // tracks how many bytes copied so far, to limit checksum range

static void RelocateRealCompressedImage(void) {
    unsigned char *base = (unsigned char *)SDRAM_TARGET_ADDRESS;
    unsigned int foundOffset;
    unsigned int streamLen;
    unsigned char *src, *dst;
    unsigned int *sizeField;
    unsigned int i;

    foundOffset = DeflateScan_FindZlibHeader(base, ZLIB_HEADER_SEARCH_START, ZLIB_HEADER_SEARCH_END);
    if (foundOffset == 0) {
        AT91F_DBGU_Printk("WARNING: zlib header not found in expected window -- skipping relocation!\n\r");
        return;
    }

    AT91F_DBGU_Printk("Found real compressed image at offset 0x");
    PrintHexWord(foundOffset);
    AT91F_DBGU_Printk("\n\r");

    // g_loadedByteCount is the exact number of bytes actually written
    // into SDRAM by the copy loop -- a precise, safe upper bound for the
    // scanner (it will never read past this, regardless of what the
    // compressed data claims).
    streamLen = DeflateScan_FindZlibStreamLength(base, foundOffset, g_loadedByteCount);
    if (streamLen == 0) {
        AT91F_DBGU_Printk("WARNING: could not determine real compressed stream length -- skipping relocation!\n\r");
        return;
    }

    AT91F_DBGU_Printk("Real compressed stream length = 0x");
    PrintHexWord(streamLen);
    AT91F_DBGU_Printk(", relocating...\n\r");

    src = base + foundOffset;
    dst = base + REAL_STREAM_DST_OFFSET;
    sizeField = (unsigned int *)(base + APP_SIZE_FIELD_OFFSET);

    // Safe backward copy: destination overlaps and sits ahead of source,
    // so copy from the end backward to avoid overwriting source bytes
    // before they're read.
    for (i = streamLen; i > 0; i--) {
        dst[i - 1] = src[i - 1];
    }

    *sizeField = streamLen;

    AT91F_DBGU_Printk("Relocation done.\n\r");
}

static void PatchAppRefreshTimer(void) {
    unsigned int *p = (unsigned int *)(SDRAM_TARGET_ADDRESS + APP_SDRC_TR_OFFSET);
    AT91F_DBGU_Printk("Patched App's own SDRC_TR to refresh more aggressively\n\r");
    *p = APP_SDRC_TR_SAFE_VALUE;
}

static void MicroDelay(volatile int count) { while (count--); }


static void Diagnostic_PrintChar(char c) {
    while (!(AT91C_BASE_DBGU->DBGU_CSR & AT91C_US_TXRDY));
    AT91C_BASE_DBGU->DBGU_THR = (unsigned int)c;
}


static int DBGU_HasChar(void) { return (AT91C_BASE_DBGU->DBGU_CSR & AT91C_US_RXRDY); }

static unsigned char DBGU_GetChar(void) {
    while (!(AT91C_BASE_DBGU->DBGU_CSR & AT91C_US_RXRDY));
    return (unsigned char)(AT91C_BASE_DBGU->DBGU_RHR & 0xFF);
}

// Boot-timeout autoboot: gives the user a few seconds to press a key and
// drop into the interactive command line; if nothing is pressed in time,
// runs 'b' (ExecutionPipeline_BootApplication) automatically. This is a
// plain busy-wait loop calibrated for the real 60MHz MCK we now run at
// (confirmed via the 'c' command) -- it's an APPROXIMATE calibration, not
// a precise hardware timer. If the actual countdown runs noticeably
// faster or slower than intended, adjust LOOPS_PER_SECOND below --
// TeraTerm's own per-line timestamps make it easy to measure the real
// elapsed time and re-tune this empirically.
#define BOOT_TIMEOUT_SECONDS   5
#define LOOPS_PER_SECOND       566000u

static void WaitForKeyOrAutoboot(void) {
    int sec;

    AT91F_DBGU_Printk("\n\rPress any key to enter command line...");

    for (sec = BOOT_TIMEOUT_SECONDS; sec > 0; sec--) {
        volatile unsigned int count = LOOPS_PER_SECOND;

        Diagnostic_PrintChar(' ');
        Diagnostic_PrintChar('0' + sec);

        while (count) {
            if (DBGU_HasChar()) {
                DBGU_GetChar();   // drain the key that interrupted the countdown
                AT91F_DBGU_Printk("\n\rFlexStor>\n\r");
                return;
            }
            count--;
        }
    }

    AT91F_DBGU_Printk("\n\rNo key pressed -- booting automatically...\n\r");
    ExecutionPipeline_BootApplication();
    // If ExecutionPipeline_BootApplication() returns (e.g. an early
    // validation failure before the jump), fall through to the normal
    // interactive prompt below, same as if 'b' had been typed manually.
    AT91F_DBGU_Printk("\n\rFlexStor>\n\r");
}

static void PrintHexByte(unsigned char b) {
    unsigned char h = b >> 4;
    unsigned char l = b & 0x0F;
    Diagnostic_PrintChar(h < 10 ? '0' + h : 'A' + h - 10);
    Diagnostic_PrintChar(l < 10 ? '0' + l : 'A' + l - 10);
}

static void PrintHexWord(unsigned int w) {
    int i;
    for (i = 3; i >= 0; i--) {
        PrintHexByte((unsigned char)((w >> (i * 8)) & 0xFF));
    }
}

// Slow clock (32.768kHz crystal) is the standard reference used by
// AT91F_CKGR_GetMainClock/AT91F_PMC_GetProcessorClock/GetMasterClock to
// measure MAINCK via CKGR_MCFR -- this lets us read the REAL, currently
// active clock configuration empirically, rather than assuming a crystal
// frequency and risking an incorrect PLL reconfiguration.
#define SLOW_CLOCK_HZ   32768

static void PrintClockInfo(void) {
    unsigned int mor    = AT91C_BASE_CKGR->CKGR_MOR;
    unsigned int pllar  = AT91C_BASE_CKGR->CKGR_PLLAR;
    unsigned int mckr   = AT91C_BASE_PMC->PMC_MCKR;
    unsigned int mainck = AT91F_CKGR_GetMainClock(AT91C_BASE_CKGR, SLOW_CLOCK_HZ);
    unsigned int pck     = AT91F_PMC_GetProcessorClock(AT91C_BASE_PMC, AT91C_BASE_CKGR, SLOW_CLOCK_HZ);
    unsigned int mck     = AT91F_PMC_GetMasterClock(AT91C_BASE_PMC, AT91C_BASE_CKGR, SLOW_CLOCK_HZ);

    AT91F_DBGU_Printk("\n\rCKGR_MOR   = 0x"); PrintHexWord(mor);
    AT91F_DBGU_Printk("\n\rCKGR_PLLAR = 0x"); PrintHexWord(pllar);
    AT91F_DBGU_Printk("\n\rPMC_MCKR   = 0x"); PrintHexWord(mckr);
    AT91F_DBGU_Printk("\n\rMAINCK (Hz) = 0x"); PrintHexWord(mainck);
    AT91F_DBGU_Printk("\n\rProcClk(Hz) = 0x"); PrintHexWord(pck);
    AT91F_DBGU_Printk("\n\rMCK    (Hz) = 0x"); PrintHexWord(mck);
    AT91F_DBGU_Printk("\n\rFlexStor> ");
}

void BitBang_SPI_Initialize(void) {
    AT91C_BASE_PMC->PMC_PCER = (1 << AT91C_ID_PIOA);
    AT91C_BASE_PIOA->PIO_PER = AT91C_PA0_MISO | AT91C_PA1_MOSI | AT91C_PA2_SPCK | AT91C_PA3_NPCS0;
    AT91C_BASE_PIOA->PIO_OER = AT91C_PA1_MOSI | AT91C_PA2_SPCK | AT91C_PA3_NPCS0;
    AT91C_BASE_PIOA->PIO_ODR = AT91C_PA0_MISO;
    AT91C_BASE_PIOA->PIO_SODR = AT91C_PA3_NPCS0;
    AT91C_BASE_PIOA->PIO_CODR = AT91C_PA2_SPCK;
    AT91C_BASE_PIOA->PIO_CODR = AT91C_PA1_MOSI;
}

void Hardware_SPI_Restore(void) {
    // Enable the SPI peripheral's clock. AppLoader's own low-level init
    // (confirmed via Ghidra decompilation of FUN_2020028c) calls the
    // AT91RM9200's built-in ROM DataFlash service (OpenSvcDataFlash, per
    // the datasheet section 13.3.5) to re-read data directly via the real
    // SPI peripheral + PDC + interrupts -- NOT the bit-banged GPIO SPI we
    // use throughout this bootloader. Without this clock enabled, the SPI
    // peripheral's registers are non-functional, which explains the
    // corrupted "Size" value AppLoader printed. AppLoader's own code
    // appears to configure the SPI controller's mode/CSR/PDC registers
    // itself once the service opens -- it just needs the peripheral
    // actually clocked for those writes to take effect.
    AT91C_BASE_PMC->PMC_PCER = (1 << AT91C_ID_SPI);

    AT91C_BASE_PIOA->PIO_PDR = AT91C_PA0_MISO | AT91C_PA1_MOSI | AT91C_PA2_SPCK | AT91C_PA3_NPCS0;
    AT91C_BASE_PIOA->PIO_ASR = AT91C_PA0_MISO | AT91C_PA1_MOSI | AT91C_PA2_SPCK | AT91C_PA3_NPCS0;
}

static void SPI_SelectDevice(void) { AT91C_BASE_PIOA->PIO_CODR = AT91C_PA3_NPCS0; MicroDelay(1); }
static void SPI_UnselectDevice(void) { AT91C_BASE_PIOA->PIO_SODR = AT91C_PA3_NPCS0; MicroDelay(1); }

static unsigned char SPI_TransferByte(unsigned char byteOut) {
    unsigned char byteIn = 0; int i; volatile unsigned int sync;
    for (i = 7; i >= 0; i--) {
        if (byteOut & (1 << i)) AT91C_BASE_PIOA->PIO_SODR = AT91C_PA1_MOSI;
        else AT91C_BASE_PIOA->PIO_CODR = AT91C_PA1_MOSI;
        AT91C_BASE_PIOA->PIO_SODR = AT91C_PA2_SPCK;
        sync = AT91C_BASE_PIOA->PIO_PDSR; sync = AT91C_BASE_PIOA->PIO_PDSR;
        if (sync & AT91C_PA0_MISO) byteIn |= (1 << i);
        AT91C_BASE_PIOA->PIO_CODR = AT91C_PA2_SPCK;
    }
    return byteIn;
}

static void DataFlash_WaitReady(void) {
    unsigned char status = 0;
    do {
        SPI_SelectDevice(); SPI_TransferByte(0xD7);
        status = SPI_TransferByte(0x00); SPI_UnselectDevice();
    } while ((status & 0x80) != 0x80);
}

static void DataFlash_WriteBuffer1(unsigned int byteOffset, unsigned char data) {
    SPI_SelectDevice(); SPI_TransferByte(0x84); SPI_TransferByte(0x00);
    SPI_TransferByte((unsigned char)((byteOffset >> 8) & 0x03));
    SPI_TransferByte((unsigned char)(byteOffset & 0xFF));
    SPI_TransferByte(data); SPI_UnselectDevice();
}

static void DataFlash_CommitBuffer1ToPage(unsigned int page) {
    unsigned int flashAddressMap = (page << 10);
    DataFlash_WaitReady(); SPI_SelectDevice(); SPI_TransferByte(0x83);
    SPI_TransferByte((unsigned char)((flashAddressMap >> 16) & 0xFF));
    SPI_TransferByte((unsigned char)((flashAddressMap >> 8) & 0xFF));
    SPI_TransferByte((unsigned char)(flashAddressMap & 0xFF));
    SPI_UnselectDevice(); DataFlash_WaitReady();
}

//*----------------------------------------------------------------------------
//* ExecutionPipeline_BootApplication
//*
//* Header skip is confirmed at 33 bytes by direct hex analysis of the
//* production firmware dump: the ARM exception vector table (Reset branch,
//* trap vectors, vectored-IRQ LDR PC entry) begins at file/page offset 0x21
//* (33 decimal), immediately preceded by a 33-byte tool-generated header
//* whose last bytes (0x19-0x1C) encode the source dataflash address
//* 0xC000C3F0 seen in the boot log ("Load FlexStorApp from dataflash[c000c3f0]").
//* Do not change this value without re-verifying against a fresh hex dump.
//*----------------------------------------------------------------------------
void ExecutionPipeline_BootApplication(void) {
    unsigned int currentPage, currentByte;
    unsigned int flashAddressMap;

    // Confirmed 33-byte header skip (see comment block above).
    unsigned int bytes_to_skip = 33;
    unsigned char *sdramPointer = (unsigned char *)SDRAM_TARGET_ADDRESS;

    g_loadChecksum = 0;
    g_loadedByteCount = 0;

    AT91F_DBGU_Printk("Initializing SDRAM...\n\r");
    AT91F_InitSDRAM();
    BitBang_SPI_Initialize();

    AT91F_DBGU_Printk("Loading OS (Aligning 33-Byte Offset)...\n\r");
    for (currentPage = START_PAGE_APP; currentPage <= END_PAGE_APP; currentPage++) {
        flashAddressMap = (currentPage << 10);
        DataFlash_WaitReady(); SPI_SelectDevice();
        SPI_TransferByte(0xE8);
        SPI_TransferByte((unsigned char)((flashAddressMap >> 16) & 0xFF));
        SPI_TransferByte((unsigned char)((flashAddressMap >> 8) & 0xFF));
        SPI_TransferByte((unsigned char)(flashAddressMap & 0xFF));
        SPI_TransferByte(0x00); SPI_TransferByte(0x00); SPI_TransferByte(0x00); SPI_TransferByte(0x00);

        for (currentByte = 0; currentByte < PAGE_SIZE_AT45DB; currentByte++) {
            unsigned char data = SPI_TransferByte(0x00);
            if (bytes_to_skip > 0) {
                bytes_to_skip--;
            } else {
                *sdramPointer++ = data;
                if (g_loadedByteCount < CHECKSUM_BYTE_LIMIT) {
                    g_loadChecksum += data;
                }
                g_loadedByteCount++;
            }
        }
        SPI_UnselectDevice();
    }

    Hardware_SPI_Restore();

    {
        char buf[16];
        int i;
        unsigned int v = g_loadChecksum;
        AT91F_DBGU_Printk("\n\rLoaded Image Checksum: 0x");
        for (i = 7; i >= 0; i--) {
            unsigned char nibble = (unsigned char)((v >> (i * 4)) & 0xF);
            buf[0] = (nibble < 10) ? ('0' + nibble) : ('A' + nibble - 10);
            buf[1] = 0;
            AT91F_DBGU_Printk(buf);
        }
        AT91F_DBGU_Printk("\n\r");
    }

    // Data integrity confirmed (checksum matches known-good reference:
    // 0x0C4011EC). Stack-base "issue" was a bug in earlier hand-decoding,
    // not a real problem -- 0x00204000 (internal SRAM top) is correct.

    RelocateRealCompressedImage();
    PatchAppRefreshTimer();

    AT91C_BASE_AIC->AIC_IDCR = 0xFFFFFFFF;
    AT91C_BASE_AIC->AIC_ICCR = 0xFFFFFFFF;

    AT91F_DBGU_Printk("BootCode Vers:0.80\n\rBootCode CS:12112\n\rBoot Param:4\n\rAll Parameters copied\x1B[2J");
    while (!(AT91C_BASE_DBGU->DBGU_CSR & AT91C_US_TXEMPTY));

    while (AT91C_BASE_DBGU->DBGU_CSR & AT91C_US_RXRDY) {
        (void)AT91C_BASE_DBGU->DBGU_RHR;
    }

    //*------------------------------------------------------------------------
    //* Minimal-impact handoff to the OS/AppLoader image now resident at
    //* SDRAM_TARGET_ADDRESS.
    //*
    //* The actual jump lives in boot_jump.s (JumpToApplication), NOT in an
    //* inline __asm{} block here: CodeWarrior's inline assembler refuses to
    //* compile any instruction that writes PC directly (it assumes __asm{}
    //* blocks always fall through). A genuine jump-and-never-return has to
    //* be real assembly source instead.
    //*
    //* JumpToApplication sets R0=4 (Boot Param, per the confirmed working
    //* boot log), forces CPSR to SVC32 with IRQ/FIQ masked, and branches
    //* directly into 0x20200000 with MOV PC,Rn -- no BL/BX, so LR is never
    //* written and there is no return address. Nothing else (SP, other
    //* registers, global/static state) is touched beyond what the
    //* preceding C code already set up.
    //*------------------------------------------------------------------------
    AT91F_DBGU_Printk("\n\rAbout to jump...\n\r");
    JumpToApplication();

    // ---------------------------------------------------------
    // THE SAFETY TRAP
    // Reached only if the image above returns control somehow.
    // ---------------------------------------------------------
    AT91F_DBGU_Printk("\n\r\n\r[!!!] OS FAILED TO BOOT AND RETURNED [!!!]\n\r");

    while (1) {
        __asm { NOP }
    }
}

static unsigned short UpdateCRC16(unsigned char data, unsigned short crc) {
    int i; crc ^= ((unsigned short)data << 8);
    for (i = 0; i < 8; i++) { if (crc & 0x8000) crc = (crc << 1) ^ 0x1021; else crc <<= 1; }
    return crc;
}

void Core_Xmodem_Receiver(unsigned int page) {
    unsigned char packetNum = 1, header, pNum, pNumInv, crcHigh, crcLow, packetBuffer[128];
    unsigned int currentPage = page, bufferOffset = 0;
    unsigned short calculatedCrc, receivedCrc;
    int i, poll_pacer;

    // For an App upload ('f', page==START_PAGE_APP), clean all the way
    // through END_PAGE_APP so a shorter upload can't leave stale trailing
    // data from an earlier, larger upload -- ExecutionPipeline_BootApplication's
    // copy loop always reads this whole fixed range regardless of the
    // actual uploaded file size, so any leftover garbage there gets
    // faithfully copied into SDRAM right after the real image.
    // For a bootloader upload ('bo', page==0), stop just before the App
    // region so this never touches App data.
    unsigned int eraseBoundary = (page == START_PAGE_APP) ? END_PAGE_APP : (START_PAGE_APP - 1);

    BitBang_SPI_Initialize();
    AT91F_DBGU_Printk("\n\rReady.\n\r");
    while (!DBGU_HasChar()) {
        Diagnostic_PrintChar('C');
        for (poll_pacer = 0; poll_pacer < 400000; poll_pacer++) if (DBGU_HasChar()) break;
    }
    while (1) {
        header = DBGU_GetChar();
        if (header == 0x04) {
            if (bufferOffset > 0) {
                while (bufferOffset < PAGE_SIZE_AT45DB) {
                    DataFlash_WriteBuffer1(bufferOffset++, 0xFF);
                }
                DataFlash_CommitBuffer1ToPage(currentPage);
                currentPage++;
            }
            AT91F_DBGU_Printk("\n\rCleaning trailing pages...\n\r");
            while (currentPage <= eraseBoundary) {
                unsigned int eraseOffset = 0;
                while (eraseOffset < PAGE_SIZE_AT45DB) {
                    DataFlash_WriteBuffer1(eraseOffset++, 0xFF);
                }
                DataFlash_CommitBuffer1ToPage(currentPage);
                currentPage++;
            }
            Diagnostic_PrintChar(0x06); return;
        }
        if (header != 0x01) { Diagnostic_PrintChar(0x15); continue; }
        pNum = DBGU_GetChar(); pNumInv = DBGU_GetChar();
        for (i = 0; i < 128; i++) packetBuffer[i] = DBGU_GetChar();
        crcHigh = DBGU_GetChar(); crcLow = DBGU_GetChar();
        receivedCrc = ((unsigned short)crcHigh << 8) | crcLow;
        calculatedCrc = 0;
        for (i = 0; i < 128; i++) calculatedCrc = UpdateCRC16(packetBuffer[i], calculatedCrc);
        if ((pNum == packetNum) && (((pNum ^ pNumInv) & 0xFF) == 0xFF) && (calculatedCrc == receivedCrc)) {
            for (i = 0; i < 128; i++) {
                DataFlash_WriteBuffer1(bufferOffset++, packetBuffer[i]);
                if (bufferOffset == PAGE_SIZE_AT45DB) { DataFlash_CommitBuffer1ToPage(currentPage++); bufferOffset = 0; }
            }
            Diagnostic_PrintChar(0x06); packetNum++;
        } else { Diagnostic_PrintChar(0x15); }
    }
}

int main() {
    char cmd[16]; int i;

    AT91F_DBGU_Printk("\n\r\n\r");
    AT91F_DBGU_Printk("========================================\n\r");
    AT91F_DBGU_Printk(" [!!!] SYSTEM COLD START / RESET [!!!]\n\r");
    AT91F_DBGU_Printk("========================================\n\r");

    WaitForKeyOrAutoboot();

    while (1) {
        i = 0; while (i < 15) {
            cmd[i] = DBGU_GetChar(); Diagnostic_PrintChar(cmd[i]);
            if (cmd[i] == '\r') { cmd[i] = 0; break; }
            i++;
        }
        if (cmd[0] == 'b' && cmd[1] == 'o') {
            Core_Xmodem_Receiver(0);
        } else if (cmd[0] == 'c') {
            PrintClockInfo();
        } else if (cmd[0] == 'b') {
            ExecutionPipeline_BootApplication();
        } else if (cmd[0] == 'f') {
            Core_Xmodem_Receiver(START_PAGE_APP);
        } else if (cmd[0] == 'v') {
            int j;
            unsigned int flashMap = (START_PAGE_APP << 10);
            unsigned char *sdram = (unsigned char *)SDRAM_TARGET_ADDRESS;

            AT91F_DBGU_Printk("\n\rInitializing...\n\r");
            AT91F_InitSDRAM();
            BitBang_SPI_Initialize();

            DataFlash_WaitReady(); SPI_SelectDevice();
            SPI_TransferByte(0xE8);
            SPI_TransferByte((unsigned char)((flashMap >> 16) & 0xFF));
            SPI_TransferByte((unsigned char)((flashMap >> 8) & 0xFF));
            SPI_TransferByte((unsigned char)(flashMap & 0xFF));
            SPI_TransferByte(0x00); SPI_TransferByte(0x00); SPI_TransferByte(0x00); SPI_TransferByte(0x00);

            AT91F_DBGU_Printk("DataFlash [Page 95]:\n\r");
            for (j = 0; j < 64; j++) {
                sdram[j] = SPI_TransferByte(0x00);
                PrintHexByte(sdram[j]); Diagnostic_PrintChar(' ');
                if ((j + 1) % 16 == 0) AT91F_DBGU_Printk("\n\r");
            }
            SPI_UnselectDevice();

            AT91F_DBGU_Printk("\n\rSDRAM [0x20200000]:\n\r");
            for (j = 0; j < 64; j++) {
                PrintHexByte(sdram[j]); Diagnostic_PrintChar(' ');
                if ((j + 1) % 16 == 0) AT91F_DBGU_Printk("\n\r");
            }
            AT91F_DBGU_Printk("\n\rFlexStor> ");
        } else {
            AT91F_DBGU_Printk("\n\rCommands: b, f, bo, v, c\n\rFlexStor> ");
        }
    }
}
