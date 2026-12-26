// A zlib stream unpacked in one go: the whole input and the whole output are in memory, which is what a streamed
// texture's chunk is. Written for this project from the format's description (RFC 1950 and 1951); several times the speed
// of the game's zlib 1.2.7, which inflates through a 512 KB buffer and copies from there.
//
//   bool finflate::Unpack(const void* in, size_t inSize, void* out, size_t outSize)
//
// True only when the stream is well formed, fills exactly outSize bytes and its own checksum (Adler-32) agrees. Never
// reads outside the input or writes outside the output, whatever the input holds. No allocation, no shared state: any
// number of threads. x64 with SSSE3.
#pragma once
#include <stdint.h>
#include <string.h>
#include <intrin.h>
#include <tmmintrin.h>

namespace finflate {

// A table entry: bits 0-7 the bits it takes, 8-11 the extra bits (or the width of a subtable), 12-15 what it is, 16-31 the
// literal, the length's or distance's base, or where the subtable starts.
enum { LITERAL = 0, BASE = 1 << 12, END = 2 << 12, SUB = 3 << 12, BAD = 4 << 12, KIND = 15 << 12 };
enum { LITBITS = 11, DISTBITS = 8, LITSIZE = 2400, DISTSIZE = 1024 };   // (primary tables and every subtable a complete code can need)

struct Tables { uint32_t lit[LITSIZE], dist[DISTSIZE]; };

inline uint32_t LitEntry(unsigned s)
{
    static const uint16_t base[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const uint8_t extra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    return s < 256 ? LITERAL | s << 16 : s == 256 ? END : s < 286 ? BASE | (uint32_t)extra[s - 257] << 8 | (uint32_t)base[s - 257] << 16 : BAD;
}
inline uint32_t DistEntry(unsigned s)
{
    static const uint16_t base[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const uint8_t extra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    return s < 30 ? BASE | (uint32_t)extra[s] << 8 | (uint32_t)base[s] << 16 : BAD;
}

// The decoding table of a canonical Huffman code given by its lengths. False: more codes than fit (or, but for the one-code
// distance table the format allows, fewer).
template <class Entry> bool Build(uint32_t* table, unsigned capacity, unsigned tableBits, const uint8_t* lengths, unsigned n, Entry entry, bool mayBeShort)
{
    unsigned count[16] = {}, next[16]; for (unsigned i = 0; i < n; ++i) ++count[lengths[i]];
    count[0] = 0; int left = 1; unsigned used = 0; for (unsigned l = 1; l < 16; ++l) { left = (left << 1) - (int)count[l]; if (left < 0) return false; used += count[l]; }
    if (left > 0 && !(mayBeShort && used <= 1)) return false;
    const unsigned size = 1u << tableBits; for (unsigned i = 0; i < size; ++i) table[i] = BAD | 1;
    unsigned code = 0; for (unsigned l = 1; l < 16; ++l) { code = (code + count[l - 1]) << 1; next[l] = code; }
    unsigned end = size;
    // subtables first: how wide each has to be is the longest code behind its first bits
    uint8_t width[1 << LITBITS]; if (tableBits < 15) { memset(width, 0, size); unsigned at[16]; memcpy(at, next, sizeof at);
        for (unsigned s = 0; s < n; ++s) { const unsigned l = lengths[s]; if (!l) continue; const unsigned c = at[l]++; if (l <= tableBits) continue;
            unsigned r = 0; for (unsigned b = 0; b < l; ++b) r |= (c >> b & 1) << (l - 1 - b); uint8_t& w = width[r & (size - 1)]; if (l - tableBits > w) w = (uint8_t)(l - tableBits); }
        for (unsigned i = 0; i < size; ++i) if (width[i]) { if (end + (1u << width[i]) > capacity) return false; table[i] = SUB | tableBits | (uint32_t)width[i] << 8 | end << 16;
            for (unsigned k = 0; k < (1u << width[i]); ++k) table[end + k] = BAD | 1; end += 1u << width[i]; } }
    for (unsigned s = 0; s < n; ++s) {
        const unsigned l = lengths[s]; if (!l) continue; const unsigned c = next[l]++; unsigned r = 0; for (unsigned b = 0; b < l; ++b) r |= (c >> b & 1) << (l - 1 - b);
        if (l <= tableBits) { const uint32_t e = entry(s) | l; for (unsigned i = r; i < size; i += 1u << l) table[i] = e; }
        else { const unsigned i = r & (size - 1), w = table[i] >> 8 & 15, start = table[i] >> 16, take = l - tableBits; const uint32_t e = entry(s) | take;
            for (unsigned k = r >> tableBits; k < (1u << w); k += 1u << take) table[start + k] = e; }
    }
    return true;
}

inline uint32_t Adler(const uint8_t* p, size_t n)
{
    uint32_t a = 1, b = 0; const __m128i weight = _mm_setr_epi8(16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1), ones = _mm_set1_epi16(1), zero = _mm_setzero_si128();
    while (n >= 16) {
        size_t blocks = n / 16; if (blocks > 345) blocks = 345;   // (5,520 bytes: the most the 32-bit sums hold)
        n -= blocks * 16; __m128i va = _mm_setzero_si128(), vb = _mm_setzero_si128(), before = _mm_setzero_si128(); const uint32_t k = (uint32_t)blocks;
        do { const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); p += 16; before = _mm_add_epi32(before, va); va = _mm_add_epi32(va, _mm_sad_epu8(x, zero));
            vb = _mm_add_epi32(vb, _mm_madd_epi16(_mm_maddubs_epi16(x, weight), ones)); } while (--blocks);
        auto sum = [](__m128i v) { v = _mm_add_epi32(v, _mm_shuffle_epi32(v, 0x4e)); v = _mm_add_epi32(v, _mm_shuffle_epi32(v, 0xb1)); return (uint32_t)_mm_cvtsi128_si32(v); };
        b = (uint32_t)(((uint64_t)b + (uint64_t)a * 16 * k + (uint64_t)sum(before) * 16 + sum(vb)) % 65521); a = (a + sum(va)) % 65521;
    }
    while (n--) { a += *p++; b += a; }   // (fewer than 16)
    return (b % 65521) << 16 | a % 65521;
}

inline bool Raw(const uint8_t*& in, const uint8_t* const inEnd, uint8_t* const outStart, uint8_t* const outEnd, Tables& t)
{
    uint64_t buf = 0; unsigned cnt = 0; uint8_t* out = outStart;
    auto fill = [&]() { while (cnt <= 56 && in < inEnd) { buf |= (uint64_t)*in++ << cnt; cnt += 8; } };
    auto take = [&](unsigned n, uint32_t& v) { if (cnt < n) { fill(); if (cnt < n) return false; } v = (uint32_t)(buf & ((1ull << n) - 1)); buf >>= n; cnt -= n; return true; };
    for (bool last = false; !last;) {
        uint32_t v; if (!take(3, v)) return false; last = (v & 1) != 0; const unsigned type = v >> 1;
        if (type == 0) {   // stored
            const unsigned odd = cnt & 7; buf >>= odd; cnt -= odd; uint32_t n, m; if (!take(16, n) || !take(16, m) || (n ^ m) != 0xffff) return false;
            while (n && cnt) { if (out == outEnd) return false; *out++ = (uint8_t)buf; buf >>= 8; cnt -= 8; --n; }
            if (n > (size_t)(inEnd - in) || n > (size_t)(outEnd - out)) return false; memcpy(out, in, n); in += n; out += n; if (!cnt) buf = 0; continue;
        }
        if (type == 3) return false;
        uint8_t len[320] = {};
        if (type == 1) { for (int i = 0; i < 288; ++i) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; for (int i = 0; i < 32; ++i) len[288 + i] = 5;
            if (!Build(t.lit, LITSIZE, LITBITS, len, 288, LitEntry, false) || !Build(t.dist, DISTSIZE, DISTBITS, len + 288, 32, DistEntry, false)) return false; }
        else {
            uint32_t nl, nd, nc; if (!take(5, nl) || !take(5, nd) || !take(4, nc)) return false; nl += 257; nd += 1; nc += 4; if (nl > 286 || nd > 30) return false;
            static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 }; uint8_t cl[19] = {}; for (uint32_t i = 0; i < nc; ++i) { if (!take(3, v)) return false; cl[order[i]] = (uint8_t)v; }
            uint32_t ct[128]; if (!Build(ct, 128, 7, cl, 19, [](unsigned s) { return (uint32_t)(s << 16); }, true)) return false;
            for (uint32_t i = 0; i < nl + nd;) {
                if (cnt < 14) fill(); const uint32_t e = ct[buf & 127]; if ((e & KIND) == BAD || cnt < (e & 255)) return false; buf >>= e & 255; cnt -= e & 255; const unsigned s = e >> 16;
                if (s < 16) { len[i++] = (uint8_t)s; continue; }
                uint32_t n; if (s == 16 && !i) return false; if (!take(s == 16 ? 2 : s == 17 ? 3 : 7, n)) return false; n += s == 18 ? 11 : 3; if (i + n > nl + nd) return false;
                const uint8_t x = s == 16 ? len[i - 1] : 0; while (n--) len[i++] = x;
            }
            if (!len[256] || !Build(t.lit, LITSIZE, LITBITS, len, nl, LitEntry, true) || !Build(t.dist, DISTSIZE, DISTBITS, len + nl, nd, DistEntry, true)) return false;
        }
        bool done = false;
        // Far from both ends: eight bytes read at once, copies that may run past their end (by fewer than 16 bytes)
        while (inEnd - in >= 24 && outEnd - out >= 280) {   // (three refills a turn: 7 + 7 + 8 bytes; three literals, a match of 258 and 15 over)
            auto refill = [&]() { uint64_t w; memcpy(&w, in, 8); buf |= w << cnt; in += (63 - cnt) >> 3; cnt |= 56; };
            refill(); uint32_t e = t.lit[buf & ((1 << LITBITS) - 1)];
            for (int k = 0; k < 3 && !(e & KIND); ++k) { *out++ = (uint8_t)(e >> 16); buf >>= e & 255; cnt -= e & 255; e = t.lit[buf & ((1 << LITBITS) - 1)]; }   // (literals of the first table take 11 bits at most: 33 of the 56)
            if (!(e & KIND)) continue;
            if (cnt < 40) refill();
            if ((e & KIND) == SUB) { buf >>= LITBITS; cnt -= LITBITS; e = t.lit[(e >> 16) + (buf & ((1u << (e >> 8 & 15)) - 1))]; }
            buf >>= e & 255; cnt -= e & 255;
            if (!(e & KIND)) { *out++ = (uint8_t)(e >> 16); continue; }
            if ((e & KIND) == END) { done = true; break; }
            if ((e & KIND) == BAD) return false;
            unsigned x = e >> 8 & 15, length = (e >> 16) + (unsigned)(buf & ((1u << x) - 1)); buf >>= x; cnt -= x; if (cnt < 30) refill();
            e = t.dist[buf & ((1 << DISTBITS) - 1)]; if ((e & KIND) == SUB) { buf >>= DISTBITS; cnt -= DISTBITS; e = t.dist[(e >> 16) + (buf & ((1u << (e >> 8 & 15)) - 1))]; }
            if ((e & KIND) != BASE) return false; buf >>= e & 255; cnt -= e & 255; x = e >> 8 & 15; const size_t dist = (e >> 16) + (size_t)(buf & ((1u << x) - 1)); buf >>= x; cnt -= x;
            if (dist > (size_t)(out - outStart)) return false;
            const uint8_t* s = out - dist; uint8_t* d = out; out += length;
            if (dist >= 16) do { _mm_storeu_si128(reinterpret_cast<__m128i*>(d), _mm_loadu_si128(reinterpret_cast<const __m128i*>(s))); d += 16; s += 16; } while (d < out);
            else if (dist >= 8) do { uint64_t w; memcpy(&w, s, 8); memcpy(d, &w, 8); d += 8; s += 8; } while (d < out);
            else if (dist == 1) memset(d, *s, length);
            else do *d++ = *s++; while (d < out);
        }
        if (cnt < 64) buf &= (1ull << cnt) - 1;   // (the bits above are bytes `in` still points at)
        while (!done) {   // near an end: every step checked
            fill(); uint32_t e = t.lit[buf & ((1 << LITBITS) - 1)]; if ((e & KIND) == SUB) { if (cnt < LITBITS) return false; buf >>= LITBITS; cnt -= LITBITS; e = t.lit[(e >> 16) + (buf & ((1u << (e >> 8 & 15)) - 1))]; }
            if ((e & KIND) == BAD || cnt < (e & 255)) return false; buf >>= e & 255; cnt -= e & 255;
            if (!(e & KIND)) { if (out == outEnd) return false; *out++ = (uint8_t)(e >> 16); continue; }
            if ((e & KIND) == END) break;
            uint32_t more; if (!take(e >> 8 & 15, more)) return false; const size_t length = (e >> 16) + more; fill();
            e = t.dist[buf & ((1 << DISTBITS) - 1)]; if ((e & KIND) == SUB) { if (cnt < DISTBITS) return false; buf >>= DISTBITS; cnt -= DISTBITS; e = t.dist[(e >> 16) + (buf & ((1u << (e >> 8 & 15)) - 1))]; }
            if ((e & KIND) != BASE || cnt < (e & 255)) return false; buf >>= e & 255; cnt -= e & 255; if (!take(e >> 8 & 15, more)) return false; const size_t dist = (e >> 16) + (size_t)more;
            if (dist > (size_t)(out - outStart) || length > (size_t)(outEnd - out)) return false; for (size_t i = 0; i < length; ++i, ++out) *out = out[-(ptrdiff_t)dist];
        }
    }
    in -= cnt >> 3;   // whole bytes read but not used
    return out == outEnd;
}

inline bool Unpack(const void* input, size_t inSize, void* output, size_t outSize)
{
    const uint8_t* in = static_cast<const uint8_t*>(input); const uint8_t* const end = in + inSize; uint8_t* const out = static_cast<uint8_t*>(output);
    if (inSize < 6 || (in[0] & 15) != 8 || (in[0] * 256 + in[1]) % 31 || (in[1] & 32)) return false;
    in += 2; Tables t; if (!Raw(in, end, out, out + outSize, t) || end - in < 4) return false;
    return ((uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3]) == Adler(out, outSize);
}

}   // namespace finflate
