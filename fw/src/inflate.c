/* Resumable inflate into the HyperRAM, see inflate.h. Canonical Huffman
 * decoding as in tinf (Joergen Ibsen): counts per code length and symbols
 * sorted by code, decoded bit by bit. */
#include "inflate.h"
#include "hram.h"

struct tree { uint16_t cnt[16]; uint16_t *sym; };

static uint16_t lit_sym[288], dst_sym[30];
static struct tree lit = { {0}, lit_sym }, dst = { {0}, dst_sym };

static struct {
    int (*in)(void);
    uint32_t bitbuf;
    int      bitcnt;
    uint8_t  final, mode, err;
    uint32_t stored;                /* bytes left in a stored block */
    uint32_t max;
} z;
enum { M_HEADER, M_STORED, M_HUFF, M_DONE };

/* output: written behind a small buffer, back-references from the HyperRAM */
static uint8_t  obuf[64];
static uint32_t obase, olen;        /* obuf holds obase .. obase + olen - 1 */
static uint8_t  cbuf[16];
static uint32_t caddr, clen;        /* HyperRAM read cache (only flushed bytes) */

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_bits[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dst_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t cl_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

static uint32_t bits(int n)
{
    while (z.bitcnt < n) {
        int c = z.in();
        if (c < 0) { z.err = 1; c = 0; }
        z.bitbuf |= (uint32_t)c << z.bitcnt;
        z.bitcnt += 8;
    }
    uint32_t v = z.bitbuf & ((1u << n) - 1u);
    z.bitbuf >>= n;
    z.bitcnt -= n;
    return v;
}

static void build(struct tree *t, const uint8_t *len, int n)
{
    uint16_t offs[16];
    for (int i = 0; i < 16; i++) t->cnt[i] = 0;
    for (int i = 0; i < n; i++) t->cnt[len[i]]++;
    t->cnt[0] = 0;
    for (int i = 0, sum = 0; i < 16; i++) {
        offs[i] = (uint16_t)sum;
        sum += t->cnt[i];
    }
    for (int i = 0; i < n; i++)
        if (len[i]) t->sym[offs[len[i]]++] = (uint16_t)i;
}

static int decode(const struct tree *t)
{
    int sum = 0, cur = 0, len = 0;
    do {
        cur = 2 * cur + (int)bits(1);
        if (++len == 16) { z.err = 1; return 0; }
        sum += t->cnt[len];
        cur -= t->cnt[len];
    } while (cur >= 0);
    return t->sym[sum + cur];
}

static void flush(void)
{
    if (olen) {
        hram_write_safe(obase, obuf, olen);
        obase += olen;
        olen = 0;
    }
}

static void put(int b)
{
    if (obase + olen >= z.max) { z.err = 1; return; }
    obuf[olen++] = (uint8_t)b;
    if (olen == sizeof obuf)
        flush();
}

static int past(uint32_t a)
{
    if (a >= obase)
        return obuf[a - obase];
    if (a - caddr >= clen) {
        caddr = a;
        clen = obase - a < sizeof cbuf ? obase - a : sizeof cbuf;
        hram_read_safe(a, cbuf, clen);
    }
    return cbuf[a - caddr];
}

/* block header; the code lengths live on the stack only meanwhile */
static void header(void)
{
    uint8_t len[288 + 32];
    z.final = (uint8_t)bits(1);
    int type = (int)bits(2);
    if (type == 0) {                    /* stored */
        z.bitbuf = 0;                   /* to the byte boundary */
        z.bitcnt = 0;
        uint32_t n = bits(16), nn = bits(16);
        if ((n ^ nn) != 0xFFFFu) z.err = 1;
        z.stored = n;
        z.mode = M_STORED;
        return;
    }
    int hlit, hdist;
    if (type == 1) {                    /* fixed codes */
        int i = 0;
        for (; i < 144; i++) len[i] = 8;
        for (; i < 256; i++) len[i] = 9;
        for (; i < 280; i++) len[i] = 7;
        for (; i < 288; i++) len[i] = 8;
        for (; i < 288 + 30; i++) len[i] = 5;
        hlit = 288;
        hdist = 30;
    } else if (type == 2) {             /* dynamic codes */
        hlit = (int)bits(5) + 257;
        hdist = (int)bits(5) + 1;
        int hclen = (int)bits(4) + 4;
        if (hlit > 286 || hdist > 30) { z.err = 1; return; }
        uint8_t cl[19];
        for (int i = 0; i < 19; i++) cl[i] = 0;
        for (int i = 0; i < hclen; i++) cl[cl_order[i]] = (uint8_t)bits(3);
        build(&dst, cl, 19);            /* the distance tree holds the code length code */
        for (int n = 0; n < hlit + hdist && !z.err; ) {
            int s = decode(&dst), v = 0, rep = 1;
            if (s < 16) v = s;
            else if (s == 16) {
                if (!n) { z.err = 1; return; }
                v = len[n - 1];
                rep = 3 + (int)bits(2);
            } else if (s == 17) rep = 3 + (int)bits(3);
            else rep = 11 + (int)bits(7);
            if (n + rep > hlit + hdist) { z.err = 1; return; }
            while (rep--) len[n++] = (uint8_t)v;
        }
    } else {
        z.err = 1;
        return;
    }
    build(&lit, len, hlit);
    build(&dst, len + hlit, hdist);
    z.mode = M_HUFF;
}

void infl_init(int (*in)(void), uint32_t max_out)
{
    z.in = in;
    z.bitbuf = 0;
    z.bitcnt = 0;
    z.final = z.err = 0;
    z.mode = M_HEADER;
    z.max = max_out;
    obase = olen = 0;
    caddr = clen = 0;
}

uint32_t infl_out(void)
{
    return obase;
}

int infl_run(uint32_t until)
{
    while (!z.err && z.mode != M_DONE && obase + olen < until) {
        if (z.mode == M_HEADER) {
            header();
        } else if (z.mode == M_STORED) {
            if (!z.stored) {
                z.mode = z.final ? M_DONE : M_HEADER;
                continue;
            }
            put((int)bits(8));
            z.stored--;
        } else {
            int s = decode(&lit);
            if (s < 256) {
                put(s);
            } else if (s == 256) {
                z.mode = z.final ? M_DONE : M_HEADER;
            } else {
                s -= 257;
                if (s >= 29) { z.err = 1; break; }
                int n = len_base[s] + (int)bits(len_bits[s]);
                int d = decode(&dst);
                if (d >= 30) { z.err = 1; break; }
                uint32_t dist = dst_base[d] + bits(d < 4 ? 0 : (d - 2) >> 1);
                if (dist > obase + olen) { z.err = 1; break; }
                while (n-- && !z.err)
                    put(past(obase + olen - dist));
            }
        }
    }
    flush();
    if (z.err) return -1;
    return z.mode != M_DONE;
}
