/*----------------------------------------------------------------------------
 * deflate_scan.h
 *
 * Minimal, standalone DEFLATE (RFC 1951) stream-length scanner for
 * bare-metal/embedded use -- no libc, no dynamic memory, no output buffer.
 *
 * WHY THIS EXISTS
 * ----------------
 * Some AT91-based tape library bootloaders (BDT FlexStor II / IBM 3573-TL
 * / Overland / Dell rebadges) store their compressed OS image inside the
 * firmware (.fbi) file at a location that AppLoader itself expects to
 * already be correct in SDRAM -- but on at least the hardware this was
 * developed against, whatever is supposed to relocate the real compressed
 * data into place (very likely AppLoader's own ROM-based DataFlash
 * service call) doesn't complete successfully. The practical fix is for
 * a custom low-level bootloader to do that relocation itself: find the
 * genuine compressed stream (it lives elsewhere in the file, with a
 * standard zlib header, 0x78 0x9C or similar) and copy it to where
 * AppLoader reads it from.
 *
 * That relocation needs to know exactly how many bytes the real
 * compressed stream occupies. Every firmware build's exact byte offset
 * and length differs slightly (different AppLoader binary sizes, code
 * changes between releases), so a value measured for one firmware file
 * is wrong for another -- previously this meant re-measuring (offline, in
 * Python, against a known-good decompression) and hardcoding a new
 * constant every time you wanted to try a different firmware release.
 *
 * This scanner removes that step entirely. It walks the DEFLATE block
 * structure (block headers, Huffman-coded literal/length/distance
 * symbols, code-length run-length codes) far enough to find exactly
 * where the compressed stream's final block ends -- WITHOUT actually
 * decompressing any data. No sliding window, no output buffer, no
 * per-firmware constants: the same compiled bootloader works with any
 * compatible firmware file, of any of these vendor/rebadge variants,
 * automatically.
 *
 * ALGORITHM
 * ---------
 * Same canonical-Huffman-decoding approach as Mark Adler's public-domain
 * reference decoder "puff.c" (part of the zlib distribution), adapted to
 * skip output entirely -- we only need to correctly consume the same
 * number of bits a real decompressor would, not produce decompressed
 * bytes. Validated against four real, different firmware files (from
 * IBM, Dell, and BDT/Qualstar OEM rebadges of the same hardware
 * platform) by cross-checking against independently-known-correct
 * decompressed lengths before being ported here.
 *
 * SAFETY
 * ------
 * This runs directly on hardware with no exception handling, so it is
 * written defensively: every function takes an explicit maximum byte
 * limit and returns an unambiguous 0 on any error (truncated input,
 * invalid/reserved block type, corrupt Huffman code, malformed dynamic
 * Huffman header). Callers MUST check for a 0 return and handle it
 * (e.g. fall back to a manual offset/length, or abort the boot with a
 * clear error message) rather than assume success.
 *----------------------------------------------------------------------------*/

#ifndef DEFLATE_SCAN_H
#define DEFLATE_SCAN_H

/* Returns the total number of bytes occupied by the full zlib container
 * (2-byte zlib header + DEFLATE compressed data + 4-byte Adler-32
 * trailer), starting at `zlibStart` within `buffer`.
 *
 * `buffer`     : pointer to the start of the data to scan (does not need
 *                to be the start of anything in particular -- only
 *                buffer[zlibStart] onward is read).
 * `zlibStart`  : offset within `buffer` where the zlib stream begins.
 *                buffer[zlibStart] must be 0x78 (the standard zlib CMF
 *                byte for a 32K window, deflate method) -- callers are
 *                expected to have located this via a simple byte scan
 *                before calling this function.
 * `bufferLimit`: total number of valid bytes available in `buffer`,
 *                counting from offset 0 -- an absolute safety bound the
 *                scanner will never read past, regardless of what the
 *                compressed data claims.
 *
 * Returns the total zlib container length in bytes on success, or 0 if
 * the stream is truncated, malformed, or exceeds `bufferLimit` before a
 * final block is found.
 */
unsigned int DeflateScan_FindZlibStreamLength(const unsigned char *buffer,
                                               unsigned int zlibStart,
                                               unsigned int bufferLimit);

/* Scans `buffer[searchStart .. searchEnd)` for the first occurrence of a
 * standard zlib header (0x78 followed by a valid FLG byte: 0x01, 0x5E,
 * 0x9C, or 0xDA -- the four combinations zlib itself actually produces).
 * Returns the offset where it was found, or 0 if not found in range
 * (note: a genuine match at offset 0 is not a meaningful case for this
 * use -- the real compressed image is never at the very start of a
 * firmware file's payload -- so 0 doubles safely as "not found").
 */
unsigned int DeflateScan_FindZlibHeader(const unsigned char *buffer,
                                        unsigned int searchStart,
                                        unsigned int searchEnd);

#endif /* DEFLATE_SCAN_H */
