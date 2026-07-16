# AT91RM9200 LTO Library Low-Level Bootloader (Reverse-Engineered)

A from-scratch, reverse-engineered replacement for the low-level bootloader
("FlexStor BoardFlasher") used by the AT91RM9200-based controller board
found in BDT FlexStor II tape libraries and their many OEM rebadges.

**This project can also fully recover ("unbrick") a controller card with
blank, corrupted, or missing DataFlash content** — including a low-level
bootloader that's gone entirely — using nothing but a serial console and
the AT91's own built-in ROM recovery loader. See "Unbricking a dead
controller card" below.

## Compatible / confirmed-working hardware

This targets the BDT FlexStor II CMLU-11 controller board (AT91RM9200,
AT45DB321D DataFlash), used as the OEM platform underneath a number of
rebadged tape libraries. Confirmed working directly:

- **IBM TS3100 / TS3200 / 3573-TL**
- **Dell** rebadge of the same platform (tested with Dell "C.30" firmware)
- **BDT FlexStor II** (the base OEM hardware itself, Qualstar-branded builds)

Very likely also applicable (same general hardware family, not yet directly
confirmed — please open an issue or PR if you've tested one):

- **Overland NEO series** libraries using the same BDT-based mechanism
- Other OEM rebadges of the BDT FlexStor II platform

## Why this exists

This board's low-level bootloader — the tiny piece of firmware responsible
for loading the much larger "AppLoader + compressed OS" application image
from DataFlash into SDRAM and jumping to it — is not distributed by any
vendor. It's effectively unrecoverable if lost, and there's no public
documentation of how it works. This project is a complete, working
reimplementation, built by reverse-engineering the platform from nothing
but a JTAG-less board, a logic-level serial console, and the genuine
firmware `.fbi` files these libraries ship.

The bulk of the work was disassembling the real "AppLoader" stage (using
Ghidra) to understand exactly what it expects from whatever loads it, then
matching that behavior — while independently confirming several genuine
hardware/configuration bugs along the way (see below).

**If you have one of these libraries with a dead or missing low-level
bootloader, this may be your only path back to a working system.**

## What's actually in this repository

| File | What it does |
|---|---|
| `main.c` | Main bootloader logic: command interpreter (`b`, `f`, `bo`, `v`, `c`), DataFlash → SDRAM copy loop, checksum verification, the boot-timeout autoboot feature, and the compressed-image relocation fix (see below). |
| `init_flash.c` | Low-level hardware init: Flash/SMC wait states, **corrected SDRAM controller (SDRC) timing** to exactly match what the real AppLoader expects. |
| `boot_jump.s` | The actual jump into the loaded application — CPU mode setup, IRQ handling, and the real `MOV PC, Rn` branch (not a C function call). |
| `jump_to_address.s` | Small generic `JumpToAddress(addr)` helper. |
| `cstartup_ads_flash.s` | Startup/exception-vector code, **including a from-measurement PLL configuration fix** so the board runs at its real, intended 60MHz clock instead of a slower Boot-ROM default. |
| `deflate_scan.c` / `deflate_scan.h` | A **standalone, from-scratch DEFLATE (RFC 1951) stream-length scanner** — see below, this is the most broadly reusable part of this project. |
| `recovery_stub/` | Source for a tiny recovery loader, uploaded directly into internal SRAM via the AT91's own built-in ROM Xmodem recovery mode, used to bootstrap a completely blank/corrupted DataFlash back to a working state. Based on Atmel's own "AT91RM9200 Basic ROM Services Bootloader" reference example, adapted for this hardware's real clock speed. See "Unbricking a dead controller card" below. |
| `prebuilt/` | **Ready-to-flash compiled binaries** — no toolchain required. See "Prebuilt binaries" below. |
| `vendor/` | Atmel's own AT91RM9200 chip-support headers (register definitions), required to build. Not original work — included with Atmel's own disclaimer intact. See Licensing. |

## The bugs this fixes (and why they matter beyond this one board)

Across an extensive reverse-engineering session, several real, independently
confirmed bugs were found and fixed — each one is documented in detail in
the source comments:

1. **SDRAM controller (`SDRC_CR`) column-width mismatch.** The bootloader
   was configuring a 9-bit column address width; the real hardware/AppLoader
   combination needs 8-bit. Getting this wrong causes AppLoader's own
   *redundant* SDRAM reconfiguration (it re-applies its own SDRC settings on
   startup) to silently remap live memory addresses mid-execution — while
   code is running from that same memory. This produces exactly the kind of
   "impossible," deterministic-but-nonsensical hang that's brutal to
   diagnose without a JTAG debugger.
2. **SPI peripheral clock never enabled.** AppLoader calls into the AT91's
   built-in ROM DataFlash service (`OpenSvcDataFlash`), which requires the
   real hardware SPI peripheral (not bit-banged GPIO) to be clocked.
3. **The real compressed OS image isn't where AppLoader expects it.**
   This was the deepest issue: the genuine compressed application image
   lives elsewhere in the firmware file, at a different offset than the
   fixed address AppLoader reads from. Something upstream (very likely
   AppLoader's own ROM DataFlash call) is supposed to relocate it into
   place — and doesn't, at least not reliably in this reconstruction.
   **This bootloader finds the real stream and relocates it itself,
   automatically, for any compatible firmware file — see below.**
4. **Clock speed.** The AT91's internal Boot ROM leaves the board running
   on `PLLB` at its own default speed (~48MHz measured), not the `PLLA`
   180MHz/60MHz configuration the real firmware assumes — causing a
   persistent UART baud-rate mismatch (garbled/wrong-speed serial output)
   that most people would reasonably assume was a hardware fault. This is
   fixed by properly configuring `PLLA` from a directly measured `MAINCK`,
   using the datasheet's documented safe clock-switch procedure.

## `deflate_scan.c`: firmware-version-independent, with no rebuild required

Different firmware releases (IBM B.90/C.30/E.80/F01, and presumably others)
put their real compressed image at slightly different byte offsets, with
different lengths — previously this meant re-measuring these values offline
in Python for every new firmware file and hardcoding them.

`deflate_scan.c` removes that entirely. It's a **standalone DEFLATE (RFC
1951) block-structure walker** — it doesn't decompress anything or produce
output; it just walks the compressed bitstream's block headers
(stored/fixed/dynamic Huffman, including full canonical Huffman decoding
and dynamic Huffman-header parsing) far enough to determine *exactly* where
a zlib stream ends. Paired with a simple byte-scan for the zlib header
itself, this lets the bootloader find and correctly relocate the real
compressed image for **any** compatible firmware file automatically, with
zero per-firmware configuration.

This part has no dependency on tape libraries, AT91 hardware, or anything
else in this repo — if you need to know exactly how many bytes a zlib/DEFLATE
stream occupies in a larger blob, without a libc, without dynamic memory,
and without decompressing anything, this might be useful to you directly.
It was validated against four real, independent firmware files (cross-checked
against Python's own `zlib` module) before being trusted here, and the host
test harness used for that validation is a good starting point if you want
to verify it against your own data (not included in this repo directly —
ask if you want it).

## Hardware / firmware compatibility

Built against and tested on a BDT FlexStor II CMLU-11 controller board
(AT91RM9200, AT45DB321D DataFlash, 32MB SDRAM), running IBM 3573-TL branded
firmware. Confirmed working with firmware releases B.90, C.30 (Dell), E.80,
and F01. Given the shared platform, this should apply equally to Dell and
Overland rebadges of the same hardware — if you try it on one, a report
(or PR updating this section) would help others.

## Prebuilt binaries

If you'd rather not set up the CodeWarrior/ADS toolchain just to try this,
`prebuilt/` has ready-to-flash compiled binaries:

| File | What it is | Firmware-specific? |
|---|---|---|
| `prebuilt/Stage1_Boot.bin` | The main low-level bootloader (this project's `main.c` + friends). | **No** — works with any compatible App/OS firmware file automatically (thanks to the DEFLATE scanner's runtime auto-detection). One binary, no rebuilding when you switch firmware versions. |
| `prebuilt/Flasher_Stub.bin` | The recovery stub (`recovery_stub/`'s compiled output), for unbricking a card with blank/corrupted DataFlash. | No — this is hardware-level, independent of any App/OS firmware. |

These are exactly what's described in "Using it" and "Unbricking a dead
controller card" below — `Stage1_Boot.bin` is what you flash via the `bo`
command (or via the recovery stub, on a blank card), and `Flasher_Stub.bin`
is what you upload via the AT91's built-in ROM Xmodem recovery mode.

If you build from source yourself, your own compiled output replaces these
one-for-one — the prebuilt binaries aren't special, just a convenience.

## Building

This project targets **CodeWarrior for ARM / ADS 1.2** (the toolchain this
board's original firmware was built with). You'll need:

- `main.c`, `init_flash.c`, `boot_jump.s`, `jump_to_address.s`,
  `cstartup_ads_flash.s`, `deflate_scan.c` as project source files.
- `vendor/AT91RM9200.h`, `vendor/lib_AT91RM9200.h`, `vendor/AT91RM9200.inc`
  on your include path.
- A linker script placing the reset vector at the correct DataFlash-boot
  entry point for your board (not included here — this depends on your
  specific CodeWarrior project setup).

`recovery_stub/` is a **separate** CodeWarrior project (its own `.mcp` file
is included) — it's built independently and only ever runs from internal
SRAM, so it doesn't need a DataFlash-boot linker setup at all. A pre-built
binary (`prebuilt/Flasher_Stub.bin`) is included if you just want to use it
directly without building it yourself.

## Terminal connection settings

All serial console interaction in this project — both the recovery stub
and the main bootloader itself — uses the same standard settings:

- **115200 baud, 8 data bits, no parity, 1 stop bit, no flow control (8N1)**
- Any standard terminal program works (PuTTY, TeraTerm, minicom, screen).
- Physical connection is via the board's DBGU header at TTL/logic level
  (3.3V) — a USB-to-TTL-serial adapter, **not** a raw RS-232 adapter.

## Using it

Once built and flashed as your low-level bootloader, it presents a simple
serial console with these commands:

| Command | What it does |
|---|---|
| `b` | Copy the App/OS image from DataFlash to SDRAM, relocate the real compressed stream automatically, and jump to it. |
| `bo` | Receive a new **low-level bootloader** image via Xmodem and flash it (this is how you update *this* bootloader itself). |
| `f` | Receive a new **App/OS firmware** (`.fbi`) image via Xmodem and flash it to DataFlash. |
| `v` | Verify/dump diagnostic info. |
| `c` | Print current clock configuration (`CKGR_MOR`, `CKGR_PLLAR`, `PMC_MCKR`, and computed `MAINCK`/`ProcClk`/`MCK`) — useful if adapting this to different hardware with a different crystal frequency. |

On cold boot, you get a 5-second countdown (`Press any key to enter command
line...`) — press any key to drop into the console, or let it time out to
boot automatically (equivalent to typing `b`).

## Unbricking a dead controller card

If DataFlash is completely blank, corrupted, or the low-level bootloader
itself is gone, you're not stuck — the AT91RM9200 has a built-in ROM-level
Xmodem recovery loader that runs before anything on DataFlash is even
touched. This project includes everything needed to go from that bare
ROM recovery mode all the way back to a fully working library.

**1. Enter the CPU's built-in ROM recovery mode.**

This happens automatically if DataFlash is already blank/corrupted. If it
isn't (e.g. you want to force recovery mode on a card that still has old
contents), you can trigger it manually:

- Locate the AT45DB321D DataFlash chip on the board.
- **Short pins 1 and 2 together** (SI and SCK) *before/during power-on*.
- Watch the serial console (115200 8N1) — you'll see a stream of `C`
  characters, which is the ROM's Xmodem receiver signaling it's ready.
- **As soon as you see the `C` characters, remove the short.**

**2. Upload `prebuilt/Flasher_Stub.bin` via Xmodem.**

With the ROM's Xmodem receiver waiting, send `prebuilt/Flasher_Stub.bin`
using your terminal program's Xmodem file-send feature. This is a tiny
(~6KB) program that loads directly into internal SRAM and runs immediately
— it initializes the AT91's ROM-based DataFlash service and gives you a
fresh Xmodem uploader targeting DataFlash itself.

**3. Upload the real low-level bootloader.**

Once the stub is running, use it to upload `prebuilt/Stage1_Boot.bin` (or
a compiled build of this project's own source, if you built it yourself)
into DataFlash. Consult `recovery_stub/main.c` for the exact prompt/protocol
this stub presents — it's a straightforward Xmodem-to-DataFlash transfer.

**4. Power-cycle.**

The board now boots from DataFlash into the freshly-flashed low-level
bootloader — from here, use its own `f` and `bo` commands normally to load
the App/OS firmware and/or update the bootloader further.

## ⚠️ Important warnings

- **This flashes the low-level bootloader itself.** A mistake here can
  leave a board that won't boot at all, with no software-level recovery
  path (this is precisely the class of failure this project exists to fix
  — don't create another one). Keep a tested, known-good build on hand
  before experimenting further, and understand your recovery path (JTAG,
  or a second known-good board) before flashing to hardware you can't
  afford to lose.
- **Clock/PLL configuration in `cstartup_ads_flash.s` is specific to this
  board's measured 12MHz main oscillator.** If you're adapting this to
  different hardware, use the `c` command to measure your actual clock
  configuration before assuming the PLL constants here apply to you.
- This is a community reverse-engineering effort, not vendor-supported
  software. No warranty, express or implied — see LICENSE.

## Acknowledgments

- Mark Adler's public-domain `puff.c` (part of the zlib distribution) for
  the canonical-Huffman-decoding approach `deflate_scan.c` is based on.
- Atmel/Microchip's AT91RM9200 datasheet, for the (correct, once found)
  SDRC register tables and PLL configuration procedure.
- Atmel's own "AT91RM9200 Basic ROM Services Bootloader" reference example,
  which `recovery_stub/` is an adapted, hardware-corrected build of.
- NSA's Ghidra, without which reverse-engineering the AppLoader binary
  would not have been remotely practical.
- The r/DataHoarder community thread that got this whole effort started.

## License

See [LICENSE](LICENSE). The Atmel-provided files under `vendor/` retain
Atmel's own header/disclaimer and are redistributed as-is; they are not
covered by this project's license. The source files under `recovery_stub/`
are an adapted build of Atmel's own reference example and likewise carry
Atmel's original header/disclaimer; `Flasher_Stub.bin` is the compiled
output of that adapted source.
