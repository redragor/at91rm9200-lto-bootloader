/*----------------------------------------------------------------------------
 * deflate_scan.c
 *
 * See deflate_scan.h for the full explanation of what this is and why it
 * exists. This implementation mirrors a Python reference version that was
 * validated against four real, different firmware files (independently
 * cross-checked against Python's own zlib module and, for two of the
 * four, against real binwalk extraction) before being ported here --
 * every code path below was exercised and produced byte-exact-correct
 * results in that testing.
 *
 * All working state is static (file-scope) rather than stack-allocated,
 * since only one scan ever runs at a time in this single-threaded
 * bootloader context, and it keeps stack usage minimal and predictable
 * on a target with a small internal-SRAM stack.
 *----------------------------------------------------------------------------*/

#include "deflate_scan.h"

#define MAXBITS            15
#define MAX_HUFF_SYMBOLS   288   /* covers literal/length (288), distance (30), and code-length (19) alphabets */
#define MAX_COMBINED_LENGTHS 316 /* max HLIT (286) + max HDIST (30) */

typedef struct {
    unsigned short count[MAXBITS + 1];
    unsigned short symbol[MAX_HUFF_SYMBOLS];
    int maxUsedBits;   /* highest length with count>0 -- decode loop can stop early */
} HuffmanTable;

typedef struct {
    const unsigned char *buf;
    unsigned int pos;      /* next byte to read into the bit buffer */
    unsigned int limit;    /* absolute safety bound -- never read buf[pos] if pos >= limit */
    unsigned int bitBuf;
    unsigned int bitCount;
    int error;             /* set to 1 the moment anything goes wrong; sticky */
} BitReader;

/* ---- Fixed tables (RFC 1951 sections 3.2.5, 3.2.6, 3.2.7) ----
 * Only the EXTRA-BIT COUNTS are needed here, not the base length/distance
 * values themselves -- since this is a scan-only implementation (we
 * never reconstruct actual output), we only need to consume the correct
 * NUMBER of extra bits for each code, never compute the values they
 * encode.
 */

static const unsigned char kLengthExtra[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
};
static const unsigned char kDistExtra[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
};
static const unsigned char kClcOrder[19] = {
    16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
};

/* ---- Bit reader ---- */

static int BitReader_GetBits(BitReader *br, int count) {
    int value = 0;
    int bit = 0;

    if (br->error) return 0;

    while (bit < count) {
        if (br->bitCount == 0) {
            if (br->pos >= br->limit) {
                br->error = 1;
                return 0;
            }
            br->bitBuf = br->buf[br->pos++];
            br->bitCount = 8;
        }
        value |= (int)((br->bitBuf & 1) << bit);
        br->bitBuf >>= 1;
        br->bitCount--;
        bit++;
    }
    return value;
}

/* ---- Canonical Huffman table construction and decoding ----
 * Same algorithm as Mark Adler's "puff.c" construct()/decode(). Builds a
 * table from an array of code lengths (0 = symbol unused), then decodes
 * one symbol at a time by extending the code one bit at a time and
 * checking whether it falls within the range of codes assigned to the
 * current length.
 */

static int Huffman_Build(HuffmanTable *h, const unsigned char *lengths, int n) {
    int symbol, len, left;
    unsigned short offs[MAXBITS + 2];

    for (len = 0; len <= MAXBITS; len++) h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++) h->count[lengths[symbol]]++;

    h->maxUsedBits = 0;
    for (len = 1; len <= MAXBITS; len++) {
        if (h->count[len] > 0) h->maxUsedBits = len;
    }

    if (h->count[0] == n) {
        /* No codes at all used in this alphabet -- valid (e.g. an empty
         * distance alphabet when a block has no back-references), but
         * decode() must never be called against this table. */
        return 0;
    }

    left = 1;
    for (len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;   /* over-subscribed: corrupt data */
    }

    offs[1] = 0;
    for (len = 1; len < MAXBITS; len++) {
        offs[len + 1] = (unsigned short)(offs[len] + h->count[len]);
    }

    for (symbol = 0; symbol < n; symbol++) {
        if (lengths[symbol] != 0) {
            h->symbol[offs[lengths[symbol]]] = (unsigned short)symbol;
            offs[lengths[symbol]]++;
        }
    }

    return 0;
}

static int Huffman_Decode(BitReader *br, const HuffmanTable *h) {
    int code = 0, first = 0, index = 0;
    int len;

    if (h->maxUsedBits == 0) {
        /* Table has no codes -- decoding against it is always an error
         * for our purposes (a well-formed stream never calls decode()
         * on an empty table). */
        br->error = 1;
        return -1;
    }

    for (len = 1; len <= MAXBITS; len++) {
        code |= BitReader_GetBits(br, 1);
        if (br->error) return -1;

        {
            int count = h->count[len];
            if (code - first < count) {
                return h->symbol[index + (code - first)];
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
    }

    br->error = 1;   /* ran out of code lengths without a match: corrupt data */
    return -1;
}

/* ---- Block handlers ---- */

static void ScanStoredBlock(BitReader *br) {
    unsigned int length;

    /* discard any partial byte currently buffered -- stored blocks are byte-aligned */
    br->bitBuf = 0;
    br->bitCount = 0;

    if (br->pos + 4 > br->limit) { br->error = 1; return; }

    length = br->buf[br->pos] | ((unsigned int)br->buf[br->pos + 1] << 8);
    /* next 2 bytes are NLEN (one's complement of length) -- not validated here */
    br->pos += 4;

    if (br->pos + length > br->limit) { br->error = 1; return; }
    br->pos += length;
}

/* Decodes literal/length + distance codes until end-of-block (256) or error. */
static void DecodeBlockCodes(BitReader *br, const HuffmanTable *litHuff, const HuffmanTable *distHuff) {
    for (;;) {
        int sym = Huffman_Decode(br, litHuff);
        if (br->error) return;

        if (sym == 256) return;               /* end of block */
        if (sym < 256) continue;               /* literal byte -- nothing else to consume */

        sym -= 257;
        if (sym < 0 || sym >= 29) { br->error = 1; return; }
        BitReader_GetBits(br, kLengthExtra[sym]);
        if (br->error) return;

        {
            int dsym = Huffman_Decode(br, distHuff);
            if (br->error) return;
            if (dsym < 0 || dsym >= 30) { br->error = 1; return; }
            BitReader_GetBits(br, kDistExtra[dsym]);
            if (br->error) return;
        }
    }
}

static void ScanFixedBlock(BitReader *br) {
    static HuffmanTable litHuff, distHuff;
    static unsigned char litLengths[288];
    static unsigned char distLengths[30];
    static int built = 0;
    int i;

    if (!built) {
        for (i = 0;   i < 144; i++) litLengths[i] = 8;
        for (i = 144; i < 256; i++) litLengths[i] = 9;
        for (i = 256; i < 280; i++) litLengths[i] = 7;
        for (i = 280; i < 288; i++) litLengths[i] = 8;
        for (i = 0;   i < 30;  i++) distLengths[i] = 5;

        Huffman_Build(&litHuff, litLengths, 288);
        Huffman_Build(&distHuff, distLengths, 30);
        built = 1;
    }

    DecodeBlockCodes(br, &litHuff, &distHuff);
}

static void ScanDynamicBlock(BitReader *br) {
    static unsigned char clcLengths[19];
    static unsigned char combinedLengths[MAX_COMBINED_LENGTHS];
    static HuffmanTable clcHuff, litHuff, distHuff;

    int hlit, hdist, hclen, i;
    int total;

    hlit  = BitReader_GetBits(br, 5) + 257;
    hdist = BitReader_GetBits(br, 5) + 1;
    hclen = BitReader_GetBits(br, 4) + 4;
    if (br->error) return;

    for (i = 0; i < 19; i++) clcLengths[i] = 0;
    for (i = 0; i < hclen; i++) {
        int v = BitReader_GetBits(br, 3);
        if (br->error) return;
        clcLengths[kClcOrder[i]] = (unsigned char)v;
    }

    if (Huffman_Build(&clcHuff, clcLengths, 19) != 0) { br->error = 1; return; }

    total = hlit + hdist;
    if (total > MAX_COMBINED_LENGTHS) { br->error = 1; return; }

    i = 0;
    while (i < total) {
        int sym = Huffman_Decode(br, &clcHuff);
        if (br->error) return;

        if (sym < 16) {
            combinedLengths[i++] = (unsigned char)sym;
        } else if (sym == 16) {
            int rep = BitReader_GetBits(br, 2) + 3;
            if (br->error || i == 0 || i + rep > total) { br->error = 1; return; }
            {
                unsigned char prev = combinedLengths[i - 1];
                while (rep-- > 0) combinedLengths[i++] = prev;
            }
        } else if (sym == 17) {
            int rep = BitReader_GetBits(br, 3) + 3;
            if (br->error || i + rep > total) { br->error = 1; return; }
            while (rep-- > 0) combinedLengths[i++] = 0;
        } else if (sym == 18) {
            int rep = BitReader_GetBits(br, 7) + 11;
            if (br->error || i + rep > total) { br->error = 1; return; }
            while (rep-- > 0) combinedLengths[i++] = 0;
        } else {
            br->error = 1;
            return;
        }
    }

    if (Huffman_Build(&litHuff, combinedLengths, hlit) != 0) { br->error = 1; return; }
    if (Huffman_Build(&distHuff, combinedLengths + hlit, hdist) != 0) { br->error = 1; return; }

    DecodeBlockCodes(br, &litHuff, &distHuff);
}

/* ---- Top-level scan ---- */

static unsigned int FindDeflateEnd(const unsigned char *buf, unsigned int start, unsigned int limit) {
    BitReader br;
    br.buf = buf;
    br.pos = start;
    br.limit = limit;
    br.bitBuf = 0;
    br.bitCount = 0;
    br.error = 0;

    for (;;) {
        int bfinal = BitReader_GetBits(&br, 1);
        int btype  = BitReader_GetBits(&br, 2);
        if (br.error) return 0;

        if (btype == 0) {
            ScanStoredBlock(&br);
        } else if (btype == 1) {
            ScanFixedBlock(&br);
        } else if (btype == 2) {
            ScanDynamicBlock(&br);
        } else {
            return 0;   /* btype == 3 is reserved/invalid */
        }
        if (br.error) return 0;

        if (bfinal) break;
    }

    return br.pos;   /* byte position immediately after the final block's last consumed byte */
}

unsigned int DeflateScan_FindZlibStreamLength(const unsigned char *buffer,
                                               unsigned int zlibStart,
                                               unsigned int bufferLimit) {
    unsigned int deflateStart = zlibStart + 2;   /* skip 2-byte zlib header (CMF, FLG) */
    unsigned int deflateEnd;

    if (deflateStart >= bufferLimit) return 0;

    deflateEnd = FindDeflateEnd(buffer, deflateStart, bufferLimit);
    if (deflateEnd == 0) return 0;

    return (deflateEnd - zlibStart) + 4;   /* +4 for the trailing Adler-32 */
}

unsigned int DeflateScan_FindZlibHeader(const unsigned char *buffer,
                                        unsigned int searchStart,
                                        unsigned int searchEnd) {
    unsigned int i;
    for (i = searchStart; i + 1 < searchEnd; i++) {
        if (buffer[i] == 0x78) {
            unsigned char flg = buffer[i + 1];
            if (flg == 0x01 || flg == 0x5E || flg == 0x9C || flg == 0xDA) {
                return i;
            }
        }
    }
    return 0;
}
