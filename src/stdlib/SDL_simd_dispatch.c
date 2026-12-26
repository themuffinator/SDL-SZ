/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#include "SDL_internal.h"
#include "SDL_simd_dispatch_c.h"
#include "../cpuinfo/SDL_cpuinfo_c.h"

#if defined(SDL_SSE4_1_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
#include <wmmintrin.h>
#endif

#if defined(SDL_AVX2_INTRINSICS) && defined(SDL_SSE4_1_INTRINSICS) && \
    (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)) && \
    ((defined(_MSC_VER) && !defined(__clang__) && (_MSC_VER >= 1920)) || \
     (defined(__clang__) && (__clang_major__ >= 7) && (defined(SDL_HAS_TARGET_ATTRIBS) || defined(__VPCLMULQDQ__))) || \
     (defined(__GNUC__) && !defined(__clang__) && (__GNUC__ >= 8) && (defined(SDL_HAS_TARGET_ATTRIBS) || defined(__VPCLMULQDQ__))))
#define SDL_SIMD_DISPATCH_HAS_VPCLMULQDQ 1
#endif

#if defined(SDL_SVE2_INTRINSICS) && (defined(__ARM_FEATURE_SVE) || defined(SDL_HAS_TARGET_ATTRIBS))
#ifndef __ARM_FEATURE_SVE
#include <arm_sve.h>
#endif
#define SDL_SIMD_DISPATCH_HAS_SVE2 1
#endif

/* ========================================================================= */
/* Pure Scalar Reference Kernels (Universal Bit-Exact Baseline)              */
/* ========================================================================= */

#if (defined(SDL_SSE2_INTRINSICS) || defined(SDL_AVX2_INTRINSICS) || defined(SDL_AVX512F_INTRINSICS)) && \
    (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
static SDL_INLINE Uint32 simd_rotate_u32_for_offset(Uint32 val, size_t byte_off)
{
    const size_t shift = (byte_off & 3u) * 8u;
    if (shift == 0u) {
        return val;
    }
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
    return (val << shift) | (val >> (32u - shift));
#else
    return (val >> shift) | (val << (32u - shift));
#endif
}
#endif

static void simd_memset4_scalar(Uint32 *dst, Uint32 val, size_t dwords)
{
    if (dwords == 0) {
        return;
    }
    if (((uintptr_t)dst & 3u) != 0) {
        Uint8 *b = (Uint8 *)dst;
        for (size_t i = 0; i < dwords; ++i) {
            SDL_memcpy(b + i * 4u, &val, 4u);
        }
        return;
    }
    Uint32 *p = dst;
    if (((uintptr_t)p & 4u) != 0) {
        *p++ = val;
        --dwords;
    }
    if (dwords >= 2u) {
        const Uint64 val8 = ((Uint64)val << 32) | (Uint64)val;
        const size_t qwords = dwords >> 1;
        Uint64 *p8 = (Uint64 *)(void *)p;
        for (size_t i = 0; i < qwords; ++i) {
            p8[i] = val8;
        }
        p += qwords << 1;
    }
    if (dwords & 1u) {
        *p = val;
    }
}

static void simd_swizzle_rgba32_scalar(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    const Uint8 m0 = (Uint8)(map[0] & 3u);
    const Uint8 m1 = (Uint8)(map[1] & 3u);
    const Uint8 m2 = (Uint8)(map[2] & 3u);
    const Uint8 m3 = (Uint8)(map[3] & 3u);
    for (size_t i = 0; i < num_pixels; ++i) {
        const Uint8 *s = src + i * 4u;
        Uint8 *d = dst + i * 4u;
        const Uint8 b0 = s[m0];
        const Uint8 b1 = s[m1];
        const Uint8 b2 = s[m2];
        const Uint8 b3 = s[m3];
        d[0] = b0;
        d[1] = b1;
        d[2] = b2;
        d[3] = b3;
    }
}

static void simd_colorkey_copy32_scalar(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const Uint32 key_masked = colorkey & mask;
    const Uint8 *sp = (const Uint8 *)src;
    Uint8 *dp = (Uint8 *)dst;
    for (size_t i = 0; i < num_pixels; ++i) {
        Uint32 px = 0;
        SDL_memcpy(&px, sp + i * 4u, 4u);
        if ((px & mask) != key_masked) {
            SDL_memcpy(dp + i * 4u, &px, 4u);
        }
    }
}

static SDL_INLINE Uint8 simd_clamp_u8(int v)
{
    if (v < 0) {
        return 0u;
    }
    if (v > 255) {
        return 255u;
    }
    return (Uint8)v;
}

static void simd_yuv420_to_rgba32_scalar(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
    for (size_t x = 0; x < width; ++x) {
        const int c = (int)y_row[x] - 16;
        const int d = (int)u_row[x >> 1] - 128;
        const int e = (int)v_row[x >> 1] - 128;
        const int r = (298 * c + 409 * e + 128) >> 8;
        const int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
        const int b = (298 * c + 516 * d + 128) >> 8;
        Uint8 *px = dst_rgba + x * 4u;
        px[0] = simd_clamp_u8(r);
        px[1] = simd_clamp_u8(g);
        px[2] = simd_clamp_u8(b);
        px[3] = 255u;
    }
}

static void simd_audio_f32_to_s16_scalar(Sint16 *dst, const float *src, size_t num_samples)
{
    for (size_t i = 0; i < num_samples; ++i) {
        float x = 0.0f;
        SDL_memcpy(&x, (const Uint8 *)src + i * sizeof(float), sizeof(float));
        if (!(x == x)) {
            x = 0.0f;
        } else if (x < -1.0f) {
            x = -1.0f;
        } else if (x > 1.0f) {
            x = 1.0f;
        }
        const Sint16 sample = (Sint16)(Sint32)(x * 32767.0f);
        SDL_memcpy((Uint8 *)dst + i * sizeof(Sint16), &sample, sizeof(Sint16));
    }
}

/* Slicing-by-8 IEEE 802.3 CRC32 table (8 KiB, initialized once thread-safely) */
static Uint32 g_crc32_tables[8][256];
static SDL_AtomicInt g_crc32_tables_ready = { 0 };
static SDL_SpinLock g_crc32_tables_lock = 0;

static void simd_ensure_crc32_tables(void)
{
    if (SDL_GetAtomicInt(&g_crc32_tables_ready) != 0) {
        return;
    }
    SDL_LockSpinlock(&g_crc32_tables_lock);
    if (SDL_GetAtomicInt(&g_crc32_tables_ready) == 0) {
        for (Uint32 i = 0; i < 256u; ++i) {
            Uint32 c = i;
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
            }
            g_crc32_tables[0][i] = c;
        }
        for (int t = 1; t < 8; ++t) {
            for (Uint32 i = 0; i < 256u; ++i) {
                const Uint32 prev = g_crc32_tables[t - 1][i];
                g_crc32_tables[t][i] = (prev >> 8) ^ g_crc32_tables[0][prev & 0xFFu];
            }
        }
        SDL_SetAtomicInt(&g_crc32_tables_ready, 1);
    }
    SDL_UnlockSpinlock(&g_crc32_tables_lock);
}

static Uint32 simd_crc32_slice8(Uint32 crc, const Uint8 *data, size_t len)
{
    Uint32 c = ~crc;
    size_t i = 0;

    while (i + 8u <= len) {
        const Uint32 lo = ((Uint32)data[i + 0]) |
                          ((Uint32)data[i + 1] << 8) |
                          ((Uint32)data[i + 2] << 16) |
                          ((Uint32)data[i + 3] << 24);
        const Uint32 hi = ((Uint32)data[i + 4]) |
                          ((Uint32)data[i + 5] << 8) |
                          ((Uint32)data[i + 6] << 16) |
                          ((Uint32)data[i + 7] << 24);
        c ^= lo;
        c = g_crc32_tables[7][c & 0xFFu] ^
            g_crc32_tables[6][(c >> 8) & 0xFFu] ^
            g_crc32_tables[5][(c >> 16) & 0xFFu] ^
            g_crc32_tables[4][(c >> 24) & 0xFFu] ^
            g_crc32_tables[3][hi & 0xFFu] ^
            g_crc32_tables[2][(hi >> 8) & 0xFFu] ^
            g_crc32_tables[1][(hi >> 16) & 0xFFu] ^
            g_crc32_tables[0][(hi >> 24) & 0xFFu];
        i += 8u;
    }

    while (i < len) {
        c = (c >> 8) ^ g_crc32_tables[0][(c ^ data[i]) & 0xFFu];
        ++i;
    }
    return ~c;
}

static void simd_stream_copy_scalar(void *dst, const void *src, size_t len)
{
    if (len == 0 || dst == src) {
        return;
    }
#ifdef HAVE_MEMCPY
    memcpy(dst, src, len);
#else
    Uint8 *d = (Uint8 *)dst;
    const Uint8 *s = (const Uint8 *)src;
    while (len--) {
        *d++ = *s++;
    }
#endif
}

/* ========================================================================= */
/* x86 / x86-64 SSE2 Kernels                                                 */
/* ========================================================================= */

#if defined(SDL_SSE2_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))

static void SDL_TARGETING("sse2") simd_memset4_sse2(Uint32 *dst, Uint32 val, size_t dwords)
{
    Uint8 *b = (Uint8 *)dst;
    if (dwords >= 4u) {
        const __m128i v = _mm_set1_epi32((int)val);
        const size_t total_bytes = dwords * 4u;
        Uint8 *const b_end = b + total_bytes;
        if (dwords >= (4u * 1024u * 1024u)) {
            _mm_storeu_si128((__m128i *)(void *)(b + 0), v);
            _mm_storeu_si128((__m128i *)(void *)(b + 16), v);
            _mm_storeu_si128((__m128i *)(void *)(b + 32), v);
            _mm_storeu_si128((__m128i *)(void *)(b + 48), v);
            Uint8 *p = (Uint8 *)(((uintptr_t)b + 64u) & ~(uintptr_t)63u);
            const __m128i va = _mm_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
            size_t rem = (size_t)(b_end - p);
            while (rem >= 128u) {
                _mm_stream_si128((__m128i *)(void *)(p + 0), va);
                _mm_stream_si128((__m128i *)(void *)(p + 16), va);
                _mm_stream_si128((__m128i *)(void *)(p + 32), va);
                _mm_stream_si128((__m128i *)(void *)(p + 48), va);
                _mm_stream_si128((__m128i *)(void *)(p + 64), va);
                _mm_stream_si128((__m128i *)(void *)(p + 80), va);
                _mm_stream_si128((__m128i *)(void *)(p + 96), va);
                _mm_stream_si128((__m128i *)(void *)(p + 112), va);
                p += 128u;
                rem -= 128u;
            }
            while (rem >= 16u) {
                _mm_stream_si128((__m128i *)(void *)p, va);
                p += 16u;
                rem -= 16u;
            }
            _mm_sfence();
            if (rem > 0) {
                _mm_storeu_si128((__m128i *)(void *)(b_end - 16u), v);
            }
            return;
        }
        _mm_storeu_si128((__m128i *)(void *)b, v);
        Uint8 *p = (Uint8 *)(((uintptr_t)b + 16u) & ~(uintptr_t)15u);
        const __m128i va = _mm_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
        size_t rem = (size_t)(b_end - p);
        while (rem >= 128u) {
            _mm_store_si128((__m128i *)(void *)(p + 0), va);
            _mm_store_si128((__m128i *)(void *)(p + 16), va);
            _mm_store_si128((__m128i *)(void *)(p + 32), va);
            _mm_store_si128((__m128i *)(void *)(p + 48), va);
            _mm_store_si128((__m128i *)(void *)(p + 64), va);
            _mm_store_si128((__m128i *)(void *)(p + 80), va);
            _mm_store_si128((__m128i *)(void *)(p + 96), va);
            _mm_store_si128((__m128i *)(void *)(p + 112), va);
            p += 128u;
            rem -= 128u;
        }
        while (rem >= 16u) {
            _mm_store_si128((__m128i *)(void *)p, va);
            p += 16u;
            rem -= 16u;
        }
        if (rem > 0) {
            _mm_storeu_si128((__m128i *)(void *)(b_end - 16u), v);
        }
        return;
    }
    while (dwords--) {
        SDL_memcpy(b, &val, 4u);
        b += 4u;
    }
}

static void SDL_TARGETING("sse2") simd_stream_copy_sse2(void *dst, const void *src, size_t len)
{
    if (len < (1024u * 1024u) || dst == src) {
        simd_stream_copy_scalar(dst, src, len);
        return;
    }
    Uint8 *d = (Uint8 *)dst;
    const Uint8 *s = (const Uint8 *)src;
    const size_t head = (64u - ((uintptr_t)d & 63u)) & 63u;
    if (head > 0) {
        simd_stream_copy_scalar(d, s, head);
        d += head;
        s += head;
        len -= head;
    }
    while (len >= 128u) {
        const __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)(s + 0));
        const __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)(s + 16));
        const __m128i v2 = _mm_loadu_si128((const __m128i *)(const void *)(s + 32));
        const __m128i v3 = _mm_loadu_si128((const __m128i *)(const void *)(s + 48));
        const __m128i v4 = _mm_loadu_si128((const __m128i *)(const void *)(s + 64));
        const __m128i v5 = _mm_loadu_si128((const __m128i *)(const void *)(s + 80));
        const __m128i v6 = _mm_loadu_si128((const __m128i *)(const void *)(s + 96));
        const __m128i v7 = _mm_loadu_si128((const __m128i *)(const void *)(s + 112));
        _mm_stream_si128((__m128i *)(void *)(d + 0), v0);
        _mm_stream_si128((__m128i *)(void *)(d + 16), v1);
        _mm_stream_si128((__m128i *)(void *)(d + 32), v2);
        _mm_stream_si128((__m128i *)(void *)(d + 48), v3);
        _mm_stream_si128((__m128i *)(void *)(d + 64), v4);
        _mm_stream_si128((__m128i *)(void *)(d + 80), v5);
        _mm_stream_si128((__m128i *)(void *)(d + 96), v6);
        _mm_stream_si128((__m128i *)(void *)(d + 112), v7);
        s += 128u;
        d += 128u;
        len -= 128u;
    }
    while (len >= 16u) {
        _mm_stream_si128((__m128i *)(void *)d, _mm_loadu_si128((const __m128i *)(const void *)s));
        s += 16u;
        d += 16u;
        len -= 16u;
    }
    _mm_sfence();
    if (len > 0) {
        simd_stream_copy_scalar(d, s, len);
    }
}

static void SDL_TARGETING("sse2") simd_colorkey_copy32_sse2(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const __m128i vmask = _mm_set1_epi32((int)mask);
    const __m128i vkey = _mm_set1_epi32((int)(colorkey & mask));
    size_t i = 0;
    for (; i + 4u <= num_pixels; i += 4u) {
        const __m128i s = _mm_loadu_si128((const __m128i *)(const void *)(src + i));
        const __m128i d = _mm_loadu_si128((const __m128i *)(const void *)(dst + i));
        const __m128i eq = _mm_cmpeq_epi32(_mm_and_si128(s, vmask), vkey);
        const __m128i out = _mm_or_si128(_mm_and_si128(eq, d), _mm_andnot_si128(eq, s));
        _mm_storeu_si128((__m128i *)(void *)(dst + i), out);
    }
    if (i < num_pixels) {
        simd_colorkey_copy32_scalar(dst + i, src + i, num_pixels - i, colorkey, mask);
    }
}

static SDL_INLINE __m128i SDL_TARGETING("sse2") sse2_clamp_0_255_epi32(__m128i v)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i c255 = _mm_set1_epi32(255);
    const __m128i gt0 = _mm_cmpgt_epi32(v, zero);
    v = _mm_and_si128(v, gt0);
    const __m128i gt255 = _mm_cmpgt_epi32(v, c255);
    return _mm_or_si128(_mm_and_si128(gt255, c255), _mm_andnot_si128(gt255, v));
}

static void SDL_TARGETING("sse2") simd_yuv420_to_rgba32_sse2(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
    const __m128i zero = _mm_setzero_si128();
    const __m128i c16 = _mm_set1_epi16(16);
    const __m128i c128 = _mm_set1_epi16(128);
    const __m128i bias = _mm_set1_epi32(128);
    const __m128i k_ce = _mm_set1_epi32((int)(((Uint32)409u << 16) | 298u));
    const __m128i k_cd_g = _mm_set1_epi32((int)(((Uint32)(Uint16)(Sint16)(-100) << 16) | 298u));
    const __m128i k_e_g = _mm_set1_epi32((int)((128u << 16) | (Uint16)(Sint16)(-208)));
    const __m128i k_cd_b = _mm_set1_epi32((int)(((Uint32)516u << 16) | 298u));
    const __m128i ones16 = _mm_set1_epi16(1);
    const __m128i alpha = _mm_set1_epi32((int)0xFF000000u);

    size_t x = 0;
    for (; x + 4u <= width; x += 4u) {
        Uint32 y4 = 0;
        SDL_memcpy(&y4, y_row + x, 4u);
        const Uint8 u0 = u_row[(x >> 1) + 0];
        const Uint8 u1 = u_row[(x >> 1) + 1];
        const Uint8 v0 = v_row[(x >> 1) + 0];
        const Uint8 v1 = v_row[(x >> 1) + 1];
        const Uint32 u4 = (Uint32)u0 | ((Uint32)u0 << 8) | ((Uint32)u1 << 16) | ((Uint32)u1 << 24);
        const Uint32 v4 = (Uint32)v0 | ((Uint32)v0 << 8) | ((Uint32)v1 << 16) | ((Uint32)v1 << 24);

        const __m128i c = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)y4), zero), c16);
        const __m128i d = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)u4), zero), c128);
        const __m128i e = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)v4), zero), c128);

        const __m128i ce = _mm_unpacklo_epi16(c, e);
        const __m128i cd = _mm_unpacklo_epi16(c, d);
        const __m128i e1 = _mm_unpacklo_epi16(e, ones16);

        const __m128i r = sse2_clamp_0_255_epi32(_mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(ce, k_ce), bias), 8));
        const __m128i g = sse2_clamp_0_255_epi32(_mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(cd, k_cd_g), _mm_madd_epi16(e1, k_e_g)), 8));
        const __m128i b = sse2_clamp_0_255_epi32(_mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(cd, k_cd_b), bias), 8));

        const __m128i rgba = _mm_or_si128(_mm_or_si128(r, _mm_slli_epi32(g, 8)),
                                          _mm_or_si128(_mm_slli_epi32(b, 16), alpha));
        _mm_storeu_si128((__m128i *)(void *)(dst_rgba + x * 4u), rgba);
    }
    if (x < width) {
        simd_yuv420_to_rgba32_scalar(dst_rgba + x * 4u, y_row + x, u_row + (x >> 1), v_row + (x >> 1), width - x);
    }
#else
    simd_yuv420_to_rgba32_scalar(dst_rgba, y_row, u_row, v_row, width);
#endif
}

static void SDL_TARGETING("sse2") simd_audio_f32_to_s16_sse2(Sint16 *dst, const float *src, size_t num_samples)
{
    const __m128 vmin = _mm_set1_ps(-1.0f);
    const __m128 vmax = _mm_set1_ps(1.0f);
    const __m128 vscale = _mm_set1_ps(32767.0f);
    size_t i = 0;

    for (; i + 8u <= num_samples; i += 8u) {
        __m128 f0 = _mm_loadu_ps(src + i);
        __m128 f1 = _mm_loadu_ps(src + i + 4u);
        f0 = _mm_and_ps(f0, _mm_cmpord_ps(f0, f0));
        f1 = _mm_and_ps(f1, _mm_cmpord_ps(f1, f1));
        f0 = _mm_min_ps(_mm_max_ps(f0, vmin), vmax);
        f1 = _mm_min_ps(_mm_max_ps(f1, vmin), vmax);
        const __m128i i0 = _mm_cvttps_epi32(_mm_mul_ps(f0, vscale));
        const __m128i i1 = _mm_cvttps_epi32(_mm_mul_ps(f1, vscale));
        _mm_storeu_si128((__m128i *)(void *)(dst + i), _mm_packs_epi32(i0, i1));
    }
    if (i < num_samples) {
        simd_audio_f32_to_s16_scalar(dst + i, src + i, num_samples - i);
    }
}

#endif /* SDL_SSE2_INTRINSICS */

/* ========================================================================= */
/* x86 / x86-64 SSE4.1 (+ SSSE3) Kernels                                     */
/* ========================================================================= */

#if defined(SDL_SSE4_1_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))

static void SDL_TARGETING("ssse3,sse4.1") simd_swizzle_rgba32_sse41(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    const Uint8 m0 = (Uint8)(map[0] & 3u);
    const Uint8 m1 = (Uint8)(map[1] & 3u);
    const Uint8 m2 = (Uint8)(map[2] & 3u);
    const Uint8 m3 = (Uint8)(map[3] & 3u);
    const __m128i shuf = _mm_setr_epi8(
        (char)(0 + m0), (char)(0 + m1), (char)(0 + m2), (char)(0 + m3),
        (char)(4 + m0), (char)(4 + m1), (char)(4 + m2), (char)(4 + m3),
        (char)(8 + m0), (char)(8 + m1), (char)(8 + m2), (char)(8 + m3),
        (char)(12 + m0), (char)(12 + m1), (char)(12 + m2), (char)(12 + m3));

    size_t i = 0;
    for (; i + 8u <= num_pixels; i += 8u) {
        const __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)(src + i * 4u));
        const __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)(src + i * 4u + 16u));
        _mm_storeu_si128((__m128i *)(void *)(dst + i * 4u), _mm_shuffle_epi8(v0, shuf));
        _mm_storeu_si128((__m128i *)(void *)(dst + i * 4u + 16u), _mm_shuffle_epi8(v1, shuf));
    }
    for (; i + 4u <= num_pixels; i += 4u) {
        const __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(src + i * 4u));
        _mm_storeu_si128((__m128i *)(void *)(dst + i * 4u), _mm_shuffle_epi8(v, shuf));
    }
    if (i < num_pixels) {
        simd_swizzle_rgba32_scalar(dst + i * 4u, src + i * 4u, num_pixels - i, map);
    }
}

static void SDL_TARGETING("sse4.1") simd_colorkey_copy32_sse41(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const __m128i vmask = _mm_set1_epi32((int)mask);
    const __m128i vkey = _mm_set1_epi32((int)(colorkey & mask));
    size_t i = 0;
    for (; i + 8u <= num_pixels; i += 8u) {
        const __m128i s0 = _mm_loadu_si128((const __m128i *)(const void *)(src + i));
        const __m128i s1 = _mm_loadu_si128((const __m128i *)(const void *)(src + i + 4u));
        const __m128i d0 = _mm_loadu_si128((const __m128i *)(const void *)(dst + i));
        const __m128i d1 = _mm_loadu_si128((const __m128i *)(const void *)(dst + i + 4u));
        const __m128i eq0 = _mm_cmpeq_epi32(_mm_and_si128(s0, vmask), vkey);
        const __m128i eq1 = _mm_cmpeq_epi32(_mm_and_si128(s1, vmask), vkey);
        _mm_storeu_si128((__m128i *)(void *)(dst + i), _mm_blendv_epi8(s0, d0, eq0));
        _mm_storeu_si128((__m128i *)(void *)(dst + i + 4u), _mm_blendv_epi8(s1, d1, eq1));
    }
    for (; i + 4u <= num_pixels; i += 4u) {
        const __m128i s = _mm_loadu_si128((const __m128i *)(const void *)(src + i));
        const __m128i d = _mm_loadu_si128((const __m128i *)(const void *)(dst + i));
        const __m128i eq = _mm_cmpeq_epi32(_mm_and_si128(s, vmask), vkey);
        _mm_storeu_si128((__m128i *)(void *)(dst + i), _mm_blendv_epi8(s, d, eq));
    }
    if (i < num_pixels) {
        simd_colorkey_copy32_scalar(dst + i, src + i, num_pixels - i, colorkey, mask);
    }
}

/* 4-stream 64B/iter IEEE 802.3 CRC32 using carry-less multiply (PCLMULQDQ) + Barrett reduction. */
static Uint32 SDL_TARGETING("sse4.1,pclmul") simd_crc32_pclmul(Uint32 crc, const Uint8 *data, size_t len)
{
    if (len < 64u) {
        return simd_crc32_slice8(crc, data, len);
    }

    const __m128i k1k2 = _mm_set_epi64x((long long)0x1c6e41596ULL, (long long)0x154442bd4ULL);
    const __m128i k3k4 = _mm_set_epi64x((long long)0x0ccaa009eULL, (long long)0x1751997d0ULL);
    const __m128i k5k6 = _mm_set_epi64x((long long)0x163cd6124ULL, (long long)0x0ccaa009eULL);
    const __m128i mu_p = _mm_set_epi64x((long long)0x1db710641ULL, (long long)0x1f7011641ULL);
    const __m128i mask32 = _mm_set_epi32(0, 0, 0, -1);

    __m128i x0 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)(data + 0)),
                               _mm_cvtsi32_si128((int)(~crc)));
    __m128i x1 = _mm_loadu_si128((const __m128i *)(const void *)(data + 16));
    __m128i x2 = _mm_loadu_si128((const __m128i *)(const void *)(data + 32));
    __m128i x3 = _mm_loadu_si128((const __m128i *)(const void *)(data + 48));
    data += 64u;
    len -= 64u;

    while (len >= 64u) {
        const __m128i y0 = _mm_loadu_si128((const __m128i *)(const void *)(data + 0));
        const __m128i y1 = _mm_loadu_si128((const __m128i *)(const void *)(data + 16));
        const __m128i y2 = _mm_loadu_si128((const __m128i *)(const void *)(data + 32));
        const __m128i y3 = _mm_loadu_si128((const __m128i *)(const void *)(data + 48));

        x0 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x0, k1k2, 0x00),
                                         _mm_clmulepi64_si128(x0, k1k2, 0x11)), y0);
        x1 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x1, k1k2, 0x00),
                                         _mm_clmulepi64_si128(x1, k1k2, 0x11)), y1);
        x2 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x2, k1k2, 0x00),
                                         _mm_clmulepi64_si128(x2, k1k2, 0x11)), y2);
        x3 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x3, k1k2, 0x00),
                                         _mm_clmulepi64_si128(x3, k1k2, 0x11)), y3);
        data += 64u;
        len -= 64u;
    }

    /* Fold 512 bits -> 128 bits */
    x1 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x0, k3k4, 0x00),
                                     _mm_clmulepi64_si128(x0, k3k4, 0x11)), x1);
    x2 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x1, k3k4, 0x00),
                                     _mm_clmulepi64_si128(x1, k3k4, 0x11)), x2);
    x0 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x2, k3k4, 0x00),
                                     _mm_clmulepi64_si128(x2, k3k4, 0x11)), x3);

    while (len >= 16u) {
        const __m128i y = _mm_loadu_si128((const __m128i *)(const void *)data);
        x0 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x0, k3k4, 0x00),
                                         _mm_clmulepi64_si128(x0, k3k4, 0x11)), y);
        data += 16u;
        len -= 16u;
    }

    /* Fold 128 bits -> 64 bits -> Barrett 32-bit reduction */
    const __m128i t = _mm_xor_si128(_mm_clmulepi64_si128(x0, k5k6, 0x00), _mm_srli_si128(x0, 8));
    const __m128i r = _mm_xor_si128(_mm_clmulepi64_si128(_mm_and_si128(t, mask32), k5k6, 0x10), _mm_srli_si128(t, 4));
    const __m128i q = _mm_clmulepi64_si128(_mm_and_si128(r, mask32), mu_p, 0x00);
    const __m128i p = _mm_clmulepi64_si128(_mm_and_si128(q, mask32), mu_p, 0x10);
    const Uint32 cur = ~(Uint32)_mm_extract_epi32(_mm_xor_si128(r, p), 1);

    if (len > 0) {
        return simd_crc32_slice8(cur, data, len);
    }
    return cur;
}

#endif /* SDL_SSE4_1_INTRINSICS */

/* ========================================================================= */
/* x86 / x86-64 AVX2 Kernels                                                 */
/* ========================================================================= */

#if defined(SDL_AVX2_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))

static void SDL_TARGETING("avx2") simd_memset4_avx2(Uint32 *dst, Uint32 val, size_t dwords)
{
    Uint8 *b = (Uint8 *)dst;
    if (dwords >= 8u) {
        const __m256i v = _mm256_set1_epi32((int)val);
        const size_t total_bytes = dwords * 4u;
        Uint8 *const b_end = b + total_bytes;
        if (dwords >= (4u * 1024u * 1024u)) {
            /* Non-temporal streaming stores for >= 4 MiB buffers bypass RFO cache traffic */
            _mm256_storeu_si256((__m256i *)(void *)(b + 0), v);
            _mm256_storeu_si256((__m256i *)(void *)(b + 32), v);
            Uint8 *p = (Uint8 *)(((uintptr_t)b + 64u) & ~(uintptr_t)63u);
            const __m256i va = _mm256_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
            size_t rem = (size_t)(b_end - p);
            while (rem >= 256u) {
                _mm256_stream_si256((__m256i *)(void *)(p + 0), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 32), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 64), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 96), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 128), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 160), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 192), va);
                _mm256_stream_si256((__m256i *)(void *)(p + 224), va);
                p += 256u;
                rem -= 256u;
            }
            while (rem >= 32u) {
                _mm256_stream_si256((__m256i *)(void *)p, va);
                p += 32u;
                rem -= 32u;
            }
            _mm_sfence();
            if (rem > 0) {
                _mm256_storeu_si256((__m256i *)(void *)(b_end - 32u), v);
            }
            _mm256_zeroupper();
            return;
        }
        _mm256_storeu_si256((__m256i *)(void *)b, v);
        Uint8 *p = (Uint8 *)(((uintptr_t)b + 32u) & ~(uintptr_t)31u);
        const __m256i va = _mm256_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
        size_t rem = (size_t)(b_end - p);
        while (rem >= 256u) {
            _mm256_store_si256((__m256i *)(void *)(p + 0), va);
            _mm256_store_si256((__m256i *)(void *)(p + 32), va);
            _mm256_store_si256((__m256i *)(void *)(p + 64), va);
            _mm256_store_si256((__m256i *)(void *)(p + 96), va);
            _mm256_store_si256((__m256i *)(void *)(p + 128), va);
            _mm256_store_si256((__m256i *)(void *)(p + 160), va);
            _mm256_store_si256((__m256i *)(void *)(p + 192), va);
            _mm256_store_si256((__m256i *)(void *)(p + 224), va);
            p += 256u;
            rem -= 256u;
        }
        while (rem >= 32u) {
            _mm256_store_si256((__m256i *)(void *)p, va);
            p += 32u;
            rem -= 32u;
        }
        if (rem > 0) {
            _mm256_storeu_si256((__m256i *)(void *)(b_end - 32u), v);
        }
        _mm256_zeroupper();
        return;
    }
    if (dwords >= 4u) {
        const __m128i v128 = _mm_set1_epi32((int)val);
        _mm_storeu_si128((__m128i *)(void *)b, v128);
        _mm_storeu_si128((__m128i *)(void *)(b + dwords * 4u - 16u), v128);
        return;
    }
    while (dwords--) {
        SDL_memcpy(b, &val, 4u);
        b += 4u;
    }
}

/* Non-temporal AVX2 streaming copy for large non-overlapping buffers (>= 1 MiB direct, >= 16 MiB via SDL_memcpy).
 * Aligns dst to a 64-byte cache line so write-combining buffers fill cleanly without partial-line splits. */
static void SDL_TARGETING("avx2") simd_stream_copy_avx2(void *dst, const void *src, size_t len)
{
    if (len < (1024u * 1024u) || dst == src) {
        simd_stream_copy_scalar(dst, src, len);
        return;
    }
    Uint8 *d = (Uint8 *)dst;
    const Uint8 *s = (const Uint8 *)src;
    const size_t head = (64u - ((uintptr_t)d & 63u)) & 63u;
    if (head > 0) {
        simd_stream_copy_scalar(d, s, head);
        d += head;
        s += head;
        len -= head;
    }
    while (len >= 128u) {
        const __m256i v0 = _mm256_loadu_si256((const __m256i *)(const void *)(s + 0));
        const __m256i v1 = _mm256_loadu_si256((const __m256i *)(const void *)(s + 32));
        const __m256i v2 = _mm256_loadu_si256((const __m256i *)(const void *)(s + 64));
        const __m256i v3 = _mm256_loadu_si256((const __m256i *)(const void *)(s + 96));
        _mm256_stream_si256((__m256i *)(void *)(d + 0), v0);
        _mm256_stream_si256((__m256i *)(void *)(d + 32), v1);
        _mm256_stream_si256((__m256i *)(void *)(d + 64), v2);
        _mm256_stream_si256((__m256i *)(void *)(d + 96), v3);
        s += 128u;
        d += 128u;
        len -= 128u;
    }
    while (len >= 32u) {
        const __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)s);
        _mm256_stream_si256((__m256i *)(void *)d, v);
        s += 32u;
        d += 32u;
        len -= 32u;
    }
    _mm_sfence();
    _mm256_zeroupper();
    if (len > 0) {
        simd_stream_copy_scalar(d, s, len);
    }
}

static void SDL_TARGETING("avx2") simd_swizzle_rgba32_avx2(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    size_t i = 0;
    if (num_pixels >= 8u) {
        const Uint8 m0 = (Uint8)(map[0] & 3u);
        const Uint8 m1 = (Uint8)(map[1] & 3u);
        const Uint8 m2 = (Uint8)(map[2] & 3u);
        const Uint8 m3 = (Uint8)(map[3] & 3u);
        const __m128i shuf128 = _mm_setr_epi8(
            (char)(0 + m0), (char)(0 + m1), (char)(0 + m2), (char)(0 + m3),
            (char)(4 + m0), (char)(4 + m1), (char)(4 + m2), (char)(4 + m3),
            (char)(8 + m0), (char)(8 + m1), (char)(8 + m2), (char)(8 + m3),
            (char)(12 + m0), (char)(12 + m1), (char)(12 + m2), (char)(12 + m3));
        const __m256i shuf = _mm256_broadcastsi128_si256(shuf128);

        for (; i + 32u <= num_pixels; i += 32u) {
            const __m256i v0 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i * 4u + 0));
            const __m256i v1 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i * 4u + 32u));
            const __m256i v2 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i * 4u + 64u));
            const __m256i v3 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i * 4u + 96u));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i * 4u + 0), _mm256_shuffle_epi8(v0, shuf));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i * 4u + 32u), _mm256_shuffle_epi8(v1, shuf));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i * 4u + 64u), _mm256_shuffle_epi8(v2, shuf));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i * 4u + 96u), _mm256_shuffle_epi8(v3, shuf));
        }
        for (; i + 8u <= num_pixels; i += 8u) {
            const __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(src + i * 4u));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i * 4u), _mm256_shuffle_epi8(v, shuf));
        }
        _mm256_zeroupper();
    }
    if (i < num_pixels) {
        simd_swizzle_rgba32_scalar(dst + i * 4u, src + i * 4u, num_pixels - i, map);
    }
}

static void SDL_TARGETING("avx2") simd_colorkey_copy32_avx2(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    size_t i = 0;
    if (num_pixels >= 8u) {
        const __m256i vmask = _mm256_set1_epi32((int)mask);
        const __m256i vkey = _mm256_set1_epi32((int)(colorkey & mask));
        for (; i + 16u <= num_pixels; i += 16u) {
            const __m256i s0 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i));
            const __m256i s1 = _mm256_loadu_si256((const __m256i *)(const void *)(src + i + 8u));
            const __m256i d0 = _mm256_loadu_si256((const __m256i *)(const void *)(dst + i));
            const __m256i d1 = _mm256_loadu_si256((const __m256i *)(const void *)(dst + i + 8u));
            const __m256i eq0 = _mm256_cmpeq_epi32(_mm256_and_si256(s0, vmask), vkey);
            const __m256i eq1 = _mm256_cmpeq_epi32(_mm256_and_si256(s1, vmask), vkey);
            _mm256_storeu_si256((__m256i *)(void *)(dst + i), _mm256_blendv_epi8(s0, d0, eq0));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i + 8u), _mm256_blendv_epi8(s1, d1, eq1));
        }
        for (; i + 8u <= num_pixels; i += 8u) {
            const __m256i s = _mm256_loadu_si256((const __m256i *)(const void *)(src + i));
            const __m256i d = _mm256_loadu_si256((const __m256i *)(const void *)(dst + i));
            const __m256i eq = _mm256_cmpeq_epi32(_mm256_and_si256(s, vmask), vkey);
            _mm256_storeu_si256((__m256i *)(void *)(dst + i), _mm256_blendv_epi8(s, d, eq));
        }
        _mm256_zeroupper();
    }
    if (i < num_pixels) {
        simd_colorkey_copy32_scalar(dst + i, src + i, num_pixels - i, colorkey, mask);
    }
}

#ifdef SDL_SIMD_DISPATCH_HAS_VPCLMULQDQ
/* 4x256-bit (128B/iter, 2x unrolled = 256B/loop) IEEE 802.3 CRC32 using VPCLMULQDQ + Barrett reduction. */
static Uint32 SDL_TARGETING("avx2,vpclmulqdq,pclmul") simd_crc32_vpclmul(Uint32 crc, const Uint8 *data, size_t len)
{
    if (len < 128u) {
        return simd_crc32_pclmul(crc, data, len);
    }

    const __m256i rk_1024 = _mm256_broadcastsi128_si256(
        _mm_set_epi64x((long long)0x14a7fe880ULL, (long long)0x1e88ef372ULL));
    const __m256i rk_512 = _mm256_broadcastsi128_si256(
        _mm_set_epi64x((long long)0x1c6e41596ULL, (long long)0x154442bd4ULL));
    const __m256i rk_256 = _mm256_broadcastsi128_si256(
        _mm_set_epi64x((long long)0x15a546366ULL, (long long)0x0f1da05aaULL));

    __m256i x0 = _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(const void *)(data + 0)),
                                  _mm256_castsi128_si256(_mm_cvtsi32_si128((int)(~crc))));
    __m256i x1 = _mm256_loadu_si256((const __m256i *)(const void *)(data + 32));
    __m256i x2 = _mm256_loadu_si256((const __m256i *)(const void *)(data + 64));
    __m256i x3 = _mm256_loadu_si256((const __m256i *)(const void *)(data + 96));
    data += 128u;
    len -= 128u;

    while (len >= 256u) {
        x0 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x0, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x0, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 0)));
        x1 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x1, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x1, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 32)));
        x2 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x2, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x2, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 64)));
        x3 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x3, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x3, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 96)));

        x0 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x0, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x0, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 128)));
        x1 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x1, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x1, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 160)));
        x2 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x2, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x2, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 192)));
        x3 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x3, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x3, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 224)));
        data += 256u;
        len -= 256u;
    }

    while (len >= 128u) {
        x0 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x0, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x0, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 0)));
        x1 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x1, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x1, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 32)));
        x2 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x2, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x2, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 64)));
        x3 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x3, rk_1024, 0x00),
                                               _mm256_clmulepi64_epi128(x3, rk_1024, 0x11)),
                              _mm256_loadu_si256((const __m256i *)(const void *)(data + 96)));
        data += 128u;
        len -= 128u;
    }

    /* Fold 4x256 (1024 bits) -> 2x256 (512 bits) -> 1x256 (256 bits) */
    x2 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x0, rk_512, 0x00),
                                           _mm256_clmulepi64_epi128(x0, rk_512, 0x11)), x2);
    x3 = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x1, rk_512, 0x00),
                                           _mm256_clmulepi64_epi128(x1, rk_512, 0x11)), x3);
    __m256i acc = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(x2, rk_256, 0x00),
                                                    _mm256_clmulepi64_epi128(x2, rk_256, 0x11)), x3);

    while (len >= 32u) {
        const __m256i y = _mm256_loadu_si256((const __m256i *)(const void *)data);
        acc = _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(acc, rk_256, 0x00),
                                                _mm256_clmulepi64_epi128(acc, rk_256, 0x11)), y);
        data += 32u;
        len -= 32u;
    }

    const __m128i acc_lo = _mm256_castsi256_si128(acc);
    const __m128i acc_hi = _mm256_extracti128_si256(acc, 1);
    _mm256_zeroupper();

    const __m128i k3k4 = _mm_set_epi64x((long long)0x0ccaa009eULL, (long long)0x1751997d0ULL);
    const __m128i k5k6 = _mm_set_epi64x((long long)0x163cd6124ULL, (long long)0x0ccaa009eULL);
    const __m128i mu_p = _mm_set_epi64x((long long)0x1db710641ULL, (long long)0x1f7011641ULL);
    const __m128i mask32 = _mm_set_epi32(0, 0, 0, -1);

    /* Fold 256 -> 128 -> 64 -> Barrett 32-bit reduction */
    __m128i x128 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(acc_lo, k3k4, 0x00),
                                               _mm_clmulepi64_si128(acc_lo, k3k4, 0x11)), acc_hi);
    if (len >= 16u) {
        const __m128i y = _mm_loadu_si128((const __m128i *)(const void *)data);
        x128 = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x128, k3k4, 0x00),
                                           _mm_clmulepi64_si128(x128, k3k4, 0x11)), y);
        data += 16u;
        len -= 16u;
    }

    const __m128i t = _mm_xor_si128(_mm_clmulepi64_si128(x128, k5k6, 0x00), _mm_srli_si128(x128, 8));
    const __m128i r = _mm_xor_si128(_mm_clmulepi64_si128(_mm_and_si128(t, mask32), k5k6, 0x10), _mm_srli_si128(t, 4));
    const __m128i q = _mm_clmulepi64_si128(_mm_and_si128(r, mask32), mu_p, 0x00);
    const __m128i p = _mm_clmulepi64_si128(_mm_and_si128(q, mask32), mu_p, 0x10);
    const Uint32 cur = ~(Uint32)_mm_extract_epi32(_mm_xor_si128(r, p), 1);

    if (len > 0) {
        return simd_crc32_slice8(cur, data, len);
    }
    return cur;
}
#endif /* SDL_SIMD_DISPATCH_HAS_VPCLMULQDQ */

static void SDL_TARGETING("avx2") simd_yuv420_to_rgba32_avx2(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
    size_t x = 0;
    if (width >= 8u) {
        const __m256i zero = _mm256_setzero_si256();
        const __m256i c255 = _mm256_set1_epi32(255);
        const __m128i c16 = _mm_set1_epi16(16);
        const __m128i c128 = _mm_set1_epi16(128);
        const __m256i bias = _mm256_set1_epi32(128);
        const __m256i k_ce = _mm256_set1_epi32((int)(((Uint32)409u << 16) | 298u));
        const __m256i k_cd_g = _mm256_set1_epi32((int)(((Uint32)(Uint16)(Sint16)(-100) << 16) | 298u));
        const __m256i k_e_g = _mm256_set1_epi32((int)((128u << 16) | (Uint16)(Sint16)(-208)));
        const __m256i k_cd_b = _mm256_set1_epi32((int)(((Uint32)516u << 16) | 298u));
        const __m128i ones16 = _mm_set1_epi16(1);
        const __m256i alpha = _mm256_set1_epi32((int)0xFF000000u);

        for (; x + 8u <= width; x += 8u) {
            Uint64 y8 = 0;
            Uint32 u4 = 0, v4 = 0;
            SDL_memcpy(&y8, y_row + x, 8u);
            SDL_memcpy(&u4, u_row + (x >> 1), 4u);
            SDL_memcpy(&v4, v_row + (x >> 1), 4u);

            const __m128i yv = _mm_loadl_epi64((const __m128i *)(const void *)&y8);
            const __m128i uv = _mm_cvtsi32_si128((int)u4);
            const __m128i vv = _mm_cvtsi32_si128((int)v4);

            const __m128i c = _mm_sub_epi16(_mm_cvtepu8_epi16(yv), c16);
            const __m128i d = _mm_sub_epi16(_mm_cvtepu8_epi16(_mm_unpacklo_epi8(uv, uv)), c128);
            const __m128i e = _mm_sub_epi16(_mm_cvtepu8_epi16(_mm_unpacklo_epi8(vv, vv)), c128);

            const __m256i ce = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c, e)), _mm_unpackhi_epi16(c, e), 1);
            const __m256i cd = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c, d)), _mm_unpackhi_epi16(c, d), 1);
            const __m256i e1 = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(e, ones16)), _mm_unpackhi_epi16(e, ones16), 1);

            __m256i r = _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(ce, k_ce), bias), 8);
            __m256i g = _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(cd, k_cd_g), _mm256_madd_epi16(e1, k_e_g)), 8);
            __m256i b = _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(cd, k_cd_b), bias), 8);

            r = _mm256_min_epi32(_mm256_max_epi32(r, zero), c255);
            g = _mm256_min_epi32(_mm256_max_epi32(g, zero), c255);
            b = _mm256_min_epi32(_mm256_max_epi32(b, zero), c255);

            const __m256i rgba = _mm256_or_si256(_mm256_or_si256(r, _mm256_slli_epi32(g, 8)),
                                                 _mm256_or_si256(_mm256_slli_epi32(b, 16), alpha));
            _mm256_storeu_si256((__m256i *)(void *)(dst_rgba + x * 4u), rgba);
        }
        _mm256_zeroupper();
    }
    if (x < width) {
        simd_yuv420_to_rgba32_scalar(dst_rgba + x * 4u, y_row + x, u_row + (x >> 1), v_row + (x >> 1), width - x);
    }
#else
    simd_yuv420_to_rgba32_scalar(dst_rgba, y_row, u_row, v_row, width);
#endif
}

static void SDL_TARGETING("avx2") simd_audio_f32_to_s16_avx2(Sint16 *dst, const float *src, size_t num_samples)
{
    size_t i = 0;

    if (num_samples >= 16u) {
        const __m256 vmin = _mm256_set1_ps(-1.0f);
        const __m256 vmax = _mm256_set1_ps(1.0f);
        const __m256 vscale = _mm256_set1_ps(32767.0f);

        for (; i + 16u <= num_samples; i += 16u) {
            __m256 f0 = _mm256_loadu_ps(src + i);
            __m256 f1 = _mm256_loadu_ps(src + i + 8u);
            f0 = _mm256_and_ps(f0, _mm256_cmp_ps(f0, f0, _CMP_ORD_Q));
            f1 = _mm256_and_ps(f1, _mm256_cmp_ps(f1, f1, _CMP_ORD_Q));
            f0 = _mm256_min_ps(_mm256_max_ps(f0, vmin), vmax);
            f1 = _mm256_min_ps(_mm256_max_ps(f1, vmin), vmax);
            const __m256i i0 = _mm256_cvttps_epi32(_mm256_mul_ps(f0, vscale));
            const __m256i i1 = _mm256_cvttps_epi32(_mm256_mul_ps(f1, vscale));
            const __m256i packed = _mm256_permute4x64_epi64(_mm256_packs_epi32(i0, i1), 0xD8);
            _mm256_storeu_si256((__m256i *)(void *)(dst + i), packed);
        }
        _mm256_zeroupper();
    }
    if (i < num_samples) {
        simd_audio_f32_to_s16_scalar(dst + i, src + i, num_samples - i);
    }
}

#endif /* SDL_AVX2_INTRINSICS */

/* ========================================================================= */
/* x86 / x86-64 AVX-512 (F / BW / VL) & AVX10 Kernels                        */
/* ========================================================================= */

#if defined(SDL_AVX512F_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))

static void SDL_TARGETING("avx512f") simd_memset4_avx512f(Uint32 *dst, Uint32 val, size_t dwords)
{
    Uint8 *b = (Uint8 *)dst;
    if (dwords >= 16u) {
        const __m512i v = _mm512_set1_epi32((int)val);
        const size_t total_bytes = dwords * 4u;
        Uint8 *const b_end = b + total_bytes;
        if (dwords >= (4u * 1024u * 1024u)) {
            _mm512_storeu_si512((void *)b, v);
            Uint8 *p = (Uint8 *)(((uintptr_t)b + 64u) & ~(uintptr_t)63u);
            const __m512i va = _mm512_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
            size_t rem = (size_t)(b_end - p);
            while (rem >= 256u) {
                _mm512_stream_si512((__m512i *)(void *)(p + 0), va);
                _mm512_stream_si512((__m512i *)(void *)(p + 64), va);
                _mm512_stream_si512((__m512i *)(void *)(p + 128), va);
                _mm512_stream_si512((__m512i *)(void *)(p + 192), va);
                p += 256u;
                rem -= 256u;
            }
            while (rem >= 64u) {
                _mm512_stream_si512((__m512i *)(void *)p, va);
                p += 64u;
                rem -= 64u;
            }
            _mm_sfence();
            if (rem > 0) {
                _mm512_storeu_si512((void *)(b_end - 64u), v);
            }
            _mm256_zeroupper();
            return;
        }
        _mm512_storeu_si512((void *)b, v);
        Uint8 *p = (Uint8 *)(((uintptr_t)b + 64u) & ~(uintptr_t)63u);
        const __m512i va = _mm512_set1_epi32((int)simd_rotate_u32_for_offset(val, (size_t)(p - b)));
        size_t rem = (size_t)(b_end - p);
        while (rem >= 256u) {
            _mm512_store_si512((void *)(p + 0), va);
            _mm512_store_si512((void *)(p + 64), va);
            _mm512_store_si512((void *)(p + 128), va);
            _mm512_store_si512((void *)(p + 192), va);
            p += 256u;
            rem -= 256u;
        }
        while (rem >= 64u) {
            _mm512_store_si512((void *)p, va);
            p += 64u;
            rem -= 64u;
        }
        if (rem > 0) {
            _mm512_storeu_si512((void *)(b_end - 64u), v);
        }
        _mm256_zeroupper();
        return;
    }
    while (dwords--) {
        SDL_memcpy(b, &val, 4u);
        b += 4u;
    }
}

static void SDL_TARGETING("avx512f") simd_stream_copy_avx512f(void *dst, const void *src, size_t len)
{
    if (len < (1024u * 1024u) || dst == src) {
        simd_stream_copy_scalar(dst, src, len);
        return;
    }
    Uint8 *d = (Uint8 *)dst;
    const Uint8 *s = (const Uint8 *)src;
    const size_t head = (64u - ((uintptr_t)d & 63u)) & 63u;
    if (head > 0) {
        simd_stream_copy_scalar(d, s, head);
        d += head;
        s += head;
        len -= head;
    }
    while (len >= 256u) {
        const __m512i v0 = _mm512_loadu_si512((const void *)(s + 0));
        const __m512i v1 = _mm512_loadu_si512((const void *)(s + 64));
        const __m512i v2 = _mm512_loadu_si512((const void *)(s + 128));
        const __m512i v3 = _mm512_loadu_si512((const void *)(s + 192));
        _mm512_stream_si512((__m512i *)(void *)(d + 0), v0);
        _mm512_stream_si512((__m512i *)(void *)(d + 64), v1);
        _mm512_stream_si512((__m512i *)(void *)(d + 128), v2);
        _mm512_stream_si512((__m512i *)(void *)(d + 192), v3);
        s += 256u;
        d += 256u;
        len -= 256u;
    }
    while (len >= 64u) {
        _mm512_stream_si512((__m512i *)(void *)d, _mm512_loadu_si512((const void *)s));
        s += 64u;
        d += 64u;
        len -= 64u;
    }
    _mm_sfence();
    _mm256_zeroupper();
    if (len > 0) {
        simd_stream_copy_scalar(d, s, len);
    }
}

static void SDL_TARGETING("avx512f") simd_colorkey_copy32_avx512f(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    size_t i = 0;
    if (num_pixels >= 16u) {
        const __m512i vmask = _mm512_set1_epi32((int)mask);
        const __m512i vkey = _mm512_set1_epi32((int)(colorkey & mask));
        for (; i + 16u <= num_pixels; i += 16u) {
            const __m512i s = _mm512_loadu_si512((const void *)(src + i));
            const __mmask16 keep = _mm512_cmpneq_epi32_mask(_mm512_and_si512(s, vmask), vkey);
            _mm512_mask_storeu_epi32((void *)(dst + i), keep, s);
        }
        _mm256_zeroupper();
    }
    if (i < num_pixels) {
        simd_colorkey_copy32_scalar(dst + i, src + i, num_pixels - i, colorkey, mask);
    }
}

static void SDL_TARGETING("avx512f") simd_audio_f32_to_s16_avx512f(Sint16 *dst, const float *src, size_t num_samples)
{
    size_t i = 0;
    if (num_samples >= 16u) {
        const __m512 vmin = _mm512_set1_ps(-1.0f);
        const __m512 vmax = _mm512_set1_ps(1.0f);
        const __m512 vscale = _mm512_set1_ps(32767.0f);

        for (; i + 16u <= num_samples; i += 16u) {
            __m512 f = _mm512_loadu_ps(src + i);
            const __mmask16 ord = _mm512_cmp_ps_mask(f, f, _CMP_ORD_Q);
            f = _mm512_maskz_mov_ps(ord, f);
            f = _mm512_min_ps(_mm512_max_ps(f, vmin), vmax);
            const __m512i iv = _mm512_cvttps_epi32(_mm512_mul_ps(f, vscale));
            _mm256_storeu_si256((__m256i *)(void *)(dst + i), _mm512_cvtepi32_epi16(iv));
        }
        _mm256_zeroupper();
    }
    if (i < num_samples) {
        simd_audio_f32_to_s16_scalar(dst + i, src + i, num_samples - i);
    }
}

static void SDL_TARGETING("avx512f,avx512bw,avx512vl") simd_swizzle_rgba32_avx512bw(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    size_t i = 0;
    if (num_pixels >= 16u) {
        const Uint8 m0 = (Uint8)(map[0] & 3u);
        const Uint8 m1 = (Uint8)(map[1] & 3u);
        const Uint8 m2 = (Uint8)(map[2] & 3u);
        const Uint8 m3 = (Uint8)(map[3] & 3u);
        const __m128i shuf128 = _mm_setr_epi8(
            (char)(0 + m0), (char)(0 + m1), (char)(0 + m2), (char)(0 + m3),
            (char)(4 + m0), (char)(4 + m1), (char)(4 + m2), (char)(4 + m3),
            (char)(8 + m0), (char)(8 + m1), (char)(8 + m2), (char)(8 + m3),
            (char)(12 + m0), (char)(12 + m1), (char)(12 + m2), (char)(12 + m3));
        const __m512i shuf = _mm512_broadcast_i32x4(shuf128);

        for (; i + 32u <= num_pixels; i += 32u) {
            const __m512i v0 = _mm512_loadu_si512((const void *)(src + i * 4u));
            const __m512i v1 = _mm512_loadu_si512((const void *)(src + i * 4u + 64u));
            _mm512_storeu_si512((void *)(dst + i * 4u), _mm512_shuffle_epi8(v0, shuf));
            _mm512_storeu_si512((void *)(dst + i * 4u + 64u), _mm512_shuffle_epi8(v1, shuf));
        }
        for (; i + 16u <= num_pixels; i += 16u) {
            const __m512i v = _mm512_loadu_si512((const void *)(src + i * 4u));
            _mm512_storeu_si512((void *)(dst + i * 4u), _mm512_shuffle_epi8(v, shuf));
        }
        _mm256_zeroupper();
    }
    if (i < num_pixels) {
        simd_swizzle_rgba32_scalar(dst + i * 4u, src + i * 4u, num_pixels - i, map);
    }
}

static void SDL_TARGETING("avx512f,avx512bw,avx512vl,avx2") simd_yuv420_to_rgba32_avx512bw(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
    size_t x = 0;
    if (width >= 16u) {
        const __m512i zero = _mm512_setzero_si512();
        const __m512i c255 = _mm512_set1_epi32(255);
        const __m256i c16 = _mm256_set1_epi16(16);
        const __m256i c128 = _mm256_set1_epi16(128);
        const __m512i bias = _mm512_set1_epi32(128);
        const __m512i k_ce = _mm512_set1_epi32((int)(((Uint32)409u << 16) | 298u));
        const __m512i k_cd_g = _mm512_set1_epi32((int)(((Uint32)(Uint16)(Sint16)(-100) << 16) | 298u));
        const __m512i k_e_g = _mm512_set1_epi32((int)((128u << 16) | (Uint16)(Sint16)(-208)));
        const __m512i k_cd_b = _mm512_set1_epi32((int)(((Uint32)516u << 16) | 298u));
        const __m256i ones16 = _mm256_set1_epi16(1);
        const __m512i alpha = _mm512_set1_epi32((int)0xFF000000u);

        for (; x + 16u <= width; x += 16u) {
            const __m128i y16 = _mm_loadu_si128((const __m128i *)(const void *)(y_row + x));
            Uint64 u8 = 0, v8 = 0;
            SDL_memcpy(&u8, u_row + (x >> 1), 8u);
            SDL_memcpy(&v8, v_row + (x >> 1), 8u);
            const __m128i u8v = _mm_loadl_epi64((const __m128i *)(const void *)&u8);
            const __m128i v8v = _mm_loadl_epi64((const __m128i *)(const void *)&v8);

            const __m256i c = _mm256_sub_epi16(_mm256_cvtepu8_epi16(y16), c16);
            const __m256i d = _mm256_sub_epi16(_mm256_cvtepu8_epi16(_mm_unpacklo_epi8(u8v, u8v)), c128);
            const __m256i e = _mm256_sub_epi16(_mm256_cvtepu8_epi16(_mm_unpacklo_epi8(v8v, v8v)), c128);

            const __m128i c_lo = _mm256_castsi256_si128(c);
            const __m128i c_hi = _mm256_extracti128_si256(c, 1);
            const __m128i d_lo = _mm256_castsi256_si128(d);
            const __m128i d_hi = _mm256_extracti128_si256(d, 1);
            const __m128i e_lo = _mm256_castsi256_si128(e);
            const __m128i e_hi = _mm256_extracti128_si256(e, 1);
            const __m128i o128 = _mm256_castsi256_si128(ones16);

            const __m256i ce_lo = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c_lo, e_lo)), _mm_unpackhi_epi16(c_lo, e_lo), 1);
            const __m256i ce_hi = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c_hi, e_hi)), _mm_unpackhi_epi16(c_hi, e_hi), 1);
            const __m256i cd_lo = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c_lo, d_lo)), _mm_unpackhi_epi16(c_lo, d_lo), 1);
            const __m256i cd_hi = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(c_hi, d_hi)), _mm_unpackhi_epi16(c_hi, d_hi), 1);
            const __m256i e1_lo = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(e_lo, o128)), _mm_unpackhi_epi16(e_lo, o128), 1);
            const __m256i e1_hi = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(e_hi, o128)), _mm_unpackhi_epi16(e_hi, o128), 1);
            const __m512i ce = _mm512_inserti64x4(_mm512_castsi256_si512(ce_lo), ce_hi, 1);
            const __m512i cd = _mm512_inserti64x4(_mm512_castsi256_si512(cd_lo), cd_hi, 1);
            const __m512i e1 = _mm512_inserti64x4(_mm512_castsi256_si512(e1_lo), e1_hi, 1);

            __m512i r = _mm512_srai_epi32(_mm512_add_epi32(_mm512_madd_epi16(ce, k_ce), bias), 8);
            __m512i g = _mm512_srai_epi32(_mm512_add_epi32(_mm512_madd_epi16(cd, k_cd_g), _mm512_madd_epi16(e1, k_e_g)), 8);
            __m512i b = _mm512_srai_epi32(_mm512_add_epi32(_mm512_madd_epi16(cd, k_cd_b), bias), 8);

            r = _mm512_min_epi32(_mm512_max_epi32(r, zero), c255);
            g = _mm512_min_epi32(_mm512_max_epi32(g, zero), c255);
            b = _mm512_min_epi32(_mm512_max_epi32(b, zero), c255);

            const __m512i rgba = _mm512_or_si512(_mm512_or_si512(r, _mm512_slli_epi32(g, 8)),
                                                 _mm512_or_si512(_mm512_slli_epi32(b, 16), alpha));
            _mm512_storeu_si512((void *)(dst_rgba + x * 4u), rgba);
        }
        _mm256_zeroupper();
    }
    if (x < width) {
        simd_yuv420_to_rgba32_scalar(dst_rgba + x * 4u, y_row + x, u_row + (x >> 1), v_row + (x >> 1), width - x);
    }
#else
    simd_yuv420_to_rgba32_scalar(dst_rgba, y_row, u_row, v_row, width);
#endif
}

#endif /* SDL_AVX512F_INTRINSICS */

/* ========================================================================= */
/* ARM64 NEON & SVE2 Kernels                                                 */
/* ========================================================================= */

#if defined(SDL_NEON_INTRINSICS) && (defined(__aarch64__) || defined(_M_ARM64))

static void simd_memset4_neon(Uint32 *dst, Uint32 val, size_t dwords)
{
    Uint8 *b = (Uint8 *)dst;
    if (dwords >= 4u) {
        const uint8x16_t v = vreinterpretq_u8_u32(vdupq_n_u32(val));
        while (dwords >= 16u) {
            vst1q_u8(b + 0, v);
            vst1q_u8(b + 16, v);
            vst1q_u8(b + 32, v);
            vst1q_u8(b + 48, v);
            b += 64u;
            dwords -= 16u;
        }
        while (dwords >= 4u) {
            vst1q_u8(b, v);
            b += 16u;
            dwords -= 4u;
        }
    }
    while (dwords--) {
        SDL_memcpy(b, &val, 4u);
        b += 4u;
    }
}

static void simd_swizzle_rgba32_neon(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    const Uint8 m0 = (Uint8)(map[0] & 3u);
    const Uint8 m1 = (Uint8)(map[1] & 3u);
    const Uint8 m2 = (Uint8)(map[2] & 3u);
    const Uint8 m3 = (Uint8)(map[3] & 3u);
    const Uint8 idx_arr[16] = {
        (Uint8)(0 + m0), (Uint8)(0 + m1), (Uint8)(0 + m2), (Uint8)(0 + m3),
        (Uint8)(4 + m0), (Uint8)(4 + m1), (Uint8)(4 + m2), (Uint8)(4 + m3),
        (Uint8)(8 + m0), (Uint8)(8 + m1), (Uint8)(8 + m2), (Uint8)(8 + m3),
        (Uint8)(12 + m0), (Uint8)(12 + m1), (Uint8)(12 + m2), (Uint8)(12 + m3)
    };
    const uint8x16_t idx = vld1q_u8(idx_arr);
    size_t i = 0;
    for (; i + 4u <= num_pixels; i += 4u) {
        const uint8x16_t v = vld1q_u8(src + i * 4u);
        vst1q_u8(dst + i * 4u, vqtbl1q_u8(v, idx));
    }
    if (i < num_pixels) {
        simd_swizzle_rgba32_scalar(dst + i * 4u, src + i * 4u, num_pixels - i, map);
    }
}

static void simd_colorkey_copy32_neon(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const uint32x4_t vmask = vdupq_n_u32(mask);
    const uint32x4_t vkey = vdupq_n_u32(colorkey & mask);
    size_t i = 0;
    for (; i + 4u <= num_pixels; i += 4u) {
        const uint32x4_t s = vld1q_u32(src + i);
        const uint32x4_t d = vld1q_u32(dst + i);
        const uint32x4_t eq = vceqq_u32(vandq_u32(s, vmask), vkey);
        vst1q_u32(dst + i, vbslq_u32(eq, d, s));
    }
    if (i < num_pixels) {
        simd_colorkey_copy32_scalar(dst + i, src + i, num_pixels - i, colorkey, mask);
    }
}

static void simd_yuv420_to_rgba32_neon(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
    const int32x4_t c16 = vdupq_n_s32(16);
    const int32x4_t c128 = vdupq_n_s32(128);
    const int32x4_t k298 = vdupq_n_s32(298);
    const int32x4_t k409 = vdupq_n_s32(409);
    const int32x4_t k100 = vdupq_n_s32(100);
    const int32x4_t k208 = vdupq_n_s32(208);
    const int32x4_t k516 = vdupq_n_s32(516);
    const uint8x8_t alpha = vdup_n_u8(255u);

    size_t x = 0;
    for (; x + 8u <= width; x += 8u) {
        const uint8x8_t y8 = vld1_u8(y_row + x);
        const uint16x8_t y16 = vmovl_u8(y8);
        const int32x4_t c_lo = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(y16))), c16);
        const int32x4_t c_hi = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(y16))), c16);

        Uint32 u4 = 0, v4 = 0;
        SDL_memcpy(&u4, u_row + (x >> 1), 4u);
        SDL_memcpy(&v4, v_row + (x >> 1), 4u);
        const uint8x8_t u_raw = vreinterpret_u8_u32(vdup_n_u32(u4));
        const uint8x8_t v_raw = vreinterpret_u8_u32(vdup_n_u32(v4));
        const uint8x8_t u_dup = vzip1_u8(u_raw, u_raw);
        const uint8x8_t v_dup = vzip1_u8(v_raw, v_raw);
        const uint16x8_t u16 = vmovl_u8(u_dup);
        const uint16x8_t v16 = vmovl_u8(v_dup);

        const int32x4_t d_lo = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(u16))), c128);
        const int32x4_t d_hi = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(u16))), c128);
        const int32x4_t e_lo = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(v16))), c128);
        const int32x4_t e_hi = vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(v16))), c128);

        const int32x4_t y_lo = vaddq_s32(vmulq_s32(c_lo, k298), c128);
        const int32x4_t y_hi = vaddq_s32(vmulq_s32(c_hi, k298), c128);

        const int32x4_t r_lo = vshrq_n_s32(vaddq_s32(y_lo, vmulq_s32(e_lo, k409)), 8);
        const int32x4_t r_hi = vshrq_n_s32(vaddq_s32(y_hi, vmulq_s32(e_hi, k409)), 8);
        const int32x4_t g_lo = vshrq_n_s32(vsubq_s32(vsubq_s32(y_lo, vmulq_s32(d_lo, k100)), vmulq_s32(e_lo, k208)), 8);
        const int32x4_t g_hi = vshrq_n_s32(vsubq_s32(vsubq_s32(y_hi, vmulq_s32(d_hi, k100)), vmulq_s32(e_hi, k208)), 8);
        const int32x4_t b_lo = vshrq_n_s32(vaddq_s32(y_lo, vmulq_s32(d_lo, k516)), 8);
        const int32x4_t b_hi = vshrq_n_s32(vaddq_s32(y_hi, vmulq_s32(d_hi, k516)), 8);

        uint8x8x4_t rgba;
        rgba.val[0] = vqmovun_s16(vcombine_s16(vqmovn_s32(r_lo), vqmovn_s32(r_hi)));
        rgba.val[1] = vqmovun_s16(vcombine_s16(vqmovn_s32(g_lo), vqmovn_s32(g_hi)));
        rgba.val[2] = vqmovun_s16(vcombine_s16(vqmovn_s32(b_lo), vqmovn_s32(b_hi)));
        rgba.val[3] = alpha;
        vst4_u8(dst_rgba + x * 4u, rgba);
    }
    if (x < width) {
        simd_yuv420_to_rgba32_scalar(dst_rgba + x * 4u, y_row + x, u_row + (x >> 1), v_row + (x >> 1), width - x);
    }
}

static void simd_audio_f32_to_s16_neon(Sint16 *dst, const float *src, size_t num_samples)
{
    const float32x4_t vmin = vdupq_n_f32(-1.0f);
    const float32x4_t vmax = vdupq_n_f32(1.0f);
    const float32x4_t vscale = vdupq_n_f32(32767.0f);
    size_t i = 0;
    for (; i + 4u <= num_samples; i += 4u) {
        float32x4_t f = vld1q_f32(src + i);
        const uint32x4_t ord = vceqq_f32(f, f);
        f = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(f), ord));
        f = vminq_f32(vmaxq_f32(f, vmin), vmax);
        const int32x4_t iv = vcvtq_s32_f32(vmulq_f32(f, vscale));
        vst1_s16(dst + i, vqmovn_s32(iv));
    }
    if (i < num_samples) {
        simd_audio_f32_to_s16_scalar(dst + i, src + i, num_samples - i);
    }
}

#endif /* SDL_NEON_INTRINSICS */

#ifdef SDL_SIMD_DISPATCH_HAS_SVE2

static void SDL_TARGETING("arch=armv8-a+sve2") simd_memset4_sve2(Uint32 *dst, Uint32 val, size_t dwords)
{
    const svuint32_t v = svdup_n_u32(val);
    size_t i = 0;
    svbool_t pg = svwhilelt_b32((uint64_t)i, (uint64_t)dwords);
    while (svptest_any(svptrue_b32(), pg)) {
        svst1_u32(pg, dst + i, v);
        i += svcntw();
        pg = svwhilelt_b32((uint64_t)i, (uint64_t)dwords);
    }
}

static void SDL_TARGETING("arch=armv8-a+sve2") simd_swizzle_rgba32_sve2(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    const Uint32 map_packed =
        ((Uint32)(map[0] & 3u)) |
        ((Uint32)(map[1] & 3u) << 8) |
        ((Uint32)(map[2] & 3u) << 16) |
        ((Uint32)(map[3] & 3u) << 24);
    const svbool_t ptrue = svptrue_b8();
    const svuint8_t base = svand_n_u8_x(ptrue, svindex_u8(0, 1), 0xFCu);
    const svuint8_t offs = svreinterpret_u8_u32(svdup_n_u32(map_packed));
    const svuint8_t idx = svadd_u8_x(ptrue, base, offs);

    const uint64_t total_bytes = (uint64_t)num_pixels * 4u;
    uint64_t byte_off = 0;
    svbool_t pg = svwhilelt_b8(byte_off, total_bytes);
    while (svptest_any(ptrue, pg)) {
        const svuint8_t v = svld1_u8(pg, src + byte_off);
        svst1_u8(pg, dst + byte_off, svtbl_u8(v, idx));
        byte_off += svcntb();
        pg = svwhilelt_b8(byte_off, total_bytes);
    }
}

static void SDL_TARGETING("arch=armv8-a+sve2") simd_colorkey_copy32_sve2(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const svuint32_t vmask = svdup_n_u32(mask);
    const svuint32_t vkey = svdup_n_u32(colorkey & mask);
    size_t i = 0;
    svbool_t pg = svwhilelt_b32((uint64_t)i, (uint64_t)num_pixels);
    while (svptest_any(svptrue_b32(), pg)) {
        const svuint32_t s = svld1_u32(pg, src + i);
        const svbool_t keep = svcmpne_u32(pg, svand_u32_z(pg, s, vmask), vkey);
        svst1_u32(keep, dst + i, s);
        i += svcntw();
        pg = svwhilelt_b32((uint64_t)i, (uint64_t)num_pixels);
    }
}

static void SDL_TARGETING("arch=armv8-a+sve2") simd_audio_f32_to_s16_sve2(Sint16 *dst, const float *src, size_t num_samples)
{
    const svfloat32_t vzero = svdup_n_f32(0.0f);
    size_t i = 0;
    svbool_t pg = svwhilelt_b32((uint64_t)i, (uint64_t)num_samples);
    while (svptest_any(svptrue_b32(), pg)) {
        svfloat32_t f = svld1_f32(pg, src + i);
        const svbool_t ord = svcmpeq_f32(pg, f, f);
        f = svsel_f32(ord, f, vzero);
        f = svmax_n_f32_x(pg, f, -1.0f);
        f = svmin_n_f32_x(pg, f, 1.0f);
        const svint32_t iv = svcvt_s32_f32_z(pg, svmul_n_f32_x(pg, f, 32767.0f));
        svst1h_s32(pg, dst + i, iv);
        i += svcntw();
        pg = svwhilelt_b32((uint64_t)i, (uint64_t)num_samples);
    }
}

#endif /* SDL_SIMD_DISPATCH_HAS_SVE2 */

/* ========================================================================= */
/* RISC-V Vector Extension (RVV 1.0) Kernels                                 */
/* ========================================================================= */

#if defined(SDL_RVV_INTRINSICS)

static void simd_memset4_rvv(Uint32 *dst, Uint32 val, size_t dwords)
{
    size_t i = 0;
    while (i < dwords) {
        const size_t vl = __riscv_vsetvl_e32m4(dwords - i);
        const vuint32m4_t v = __riscv_vmv_v_x_u32m4(val, vl);
        __riscv_vse32_v_u32m4(dst + i, v, vl);
        i += vl;
    }
}

static void simd_colorkey_copy32_rvv(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    const Uint32 key_masked = colorkey & mask;
    size_t i = 0;
    while (i < num_pixels) {
        const size_t vl = __riscv_vsetvl_e32m4(num_pixels - i);
        const vuint32m4_t s = __riscv_vle32_v_u32m4(src + i, vl);
        const vuint32m4_t masked = __riscv_vand_vx_u32m4(s, mask, vl);
        const vbool8_t keep = __riscv_vmsne_vx_u32m4_b8(masked, key_masked, vl);
        __riscv_vse32_v_u32m4_m(keep, dst + i, s, vl);
        i += vl;
    }
}

static void simd_audio_f32_to_s16_rvv(Sint16 *dst, const float *src, size_t num_samples)
{
    size_t i = 0;
    while (i < num_samples) {
        const size_t vl = __riscv_vsetvl_e32m4(num_samples - i);
        vfloat32m4_t f = __riscv_vle32_v_f32m4(src + i, vl);
        const vbool8_t ord = __riscv_vmfeq_vv_f32m4_b8(f, f, vl);
        f = __riscv_vfmerge_vfm_f32m4(f, 0.0f, __riscv_vmnot_m_b8(ord, vl), vl);
        f = __riscv_vfmax_vf_f32m4(f, -1.0f, vl);
        f = __riscv_vfmin_vf_f32m4(f, 1.0f, vl);
        f = __riscv_vfmul_vf_f32m4(f, 32767.0f, vl);
        const vint32m4_t iv = __riscv_vfcvt_rtz_x_f_v_i32m4(f, vl);
        const vint16m2_t s16 = __riscv_vncvt_x_x_w_i16m2(iv, vl);
        __riscv_vse16_v_i16m2(dst + i, s16, vl);
        i += vl;
    }
}

#endif /* SDL_RVV_INTRINSICS */

/* ========================================================================= */
/* Runtime Function-Pointer Dispatch Table Selection                         */
/* ========================================================================= */

#define SDL_SIMD_DISPATCH_SLOTS 16u

static SDL_SIMDDispatchTable g_simd_dispatch_slots[SDL_SIMD_DISPATCH_SLOTS];
static Uint32 g_simd_dispatch_slot_idx = 0;
static void *g_simd_dispatch_ptr = NULL;
static SDL_SpinLock g_simd_dispatch_lock = 0;

static void simd_select_dispatch_table(SDL_SIMDDispatchTable *tbl)
{
    simd_ensure_crc32_tables();
    tbl->backend_name = "Scalar";
    tbl->fn_memset4 = simd_memset4_scalar;
    tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_scalar;
    tbl->fn_colorkey_copy32 = simd_colorkey_copy32_scalar;
    tbl->fn_yuv420_to_rgba32_row = simd_yuv420_to_rgba32_scalar;
    tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_scalar;
    tbl->fn_crc32 = simd_crc32_slice8;
    tbl->fn_stream_copy = simd_stream_copy_scalar;

#if defined(SDL_SSE2_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    if (SDL_HasSSE2()) {
        tbl->backend_name = "SSE2";
        tbl->fn_memset4 = simd_memset4_sse2;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_sse2;
        tbl->fn_yuv420_to_rgba32_row = simd_yuv420_to_rgba32_sse2;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_sse2;
        tbl->fn_stream_copy = simd_stream_copy_sse2;
    }
#endif

#if defined(SDL_SSE4_1_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    if (SDL_HasSSE2() && SDL_HasSSE41()) {
        tbl->backend_name = "SSE4.1";
        tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_sse41;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_sse41;
        if (SDL_HasPCLMULQDQ()) {
            tbl->fn_crc32 = simd_crc32_pclmul;
        }
    }
#endif

#if defined(SDL_AVX2_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    if (SDL_HasAVX2()) {
        tbl->backend_name = "AVX2";
        tbl->fn_memset4 = simd_memset4_avx2;
        tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_avx2;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_avx2;
        tbl->fn_yuv420_to_rgba32_row = simd_yuv420_to_rgba32_avx2;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_avx2;
        tbl->fn_stream_copy = simd_stream_copy_avx2;
#ifdef SDL_SIMD_DISPATCH_HAS_VPCLMULQDQ
        if (SDL_HasVPCLMULQDQ() && SDL_HasSSE41() && SDL_HasPCLMULQDQ()) {
            tbl->fn_crc32 = simd_crc32_vpclmul;
        }
#endif
    }
#endif

#if defined(SDL_AVX512F_INTRINSICS) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    if (SDL_HasAVX512F()) {
        tbl->backend_name = SDL_HasAVX10() ? "AVX10/AVX-512" : "AVX-512";
        tbl->fn_memset4 = simd_memset4_avx512f;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_avx512f;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_avx512f;
        tbl->fn_stream_copy = simd_stream_copy_avx512f;
        if (SDL_HasAVX512BW() && SDL_HasAVX512VL()) {
            tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_avx512bw;
            if (SDL_HasAVX2()) {
                tbl->fn_yuv420_to_rgba32_row = simd_yuv420_to_rgba32_avx512bw;
            }
        }
    }
#endif

#if defined(SDL_NEON_INTRINSICS) && (defined(__aarch64__) || defined(_M_ARM64))
    if (SDL_HasNEON()) {
        tbl->backend_name = "NEON";
        tbl->fn_memset4 = simd_memset4_neon;
        tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_neon;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_neon;
        tbl->fn_yuv420_to_rgba32_row = simd_yuv420_to_rgba32_neon;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_neon;
        tbl->fn_crc32 = simd_crc32_slice8;
    }
#endif

#ifdef SDL_SIMD_DISPATCH_HAS_SVE2
    if (SDL_HasSVE2()) {
        tbl->backend_name = SDL_HasARMSME() ? "SVE2/SME" : "SVE2";
        tbl->fn_memset4 = simd_memset4_sve2;
        tbl->fn_swizzle_rgba32 = simd_swizzle_rgba32_sve2;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_sve2;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_sve2;
        tbl->fn_crc32 = simd_crc32_slice8;
    }
#endif

#if defined(SDL_RVV_INTRINSICS)
    if (SDL_HasRISCVRVV()) {
        tbl->backend_name = "RVV-1.0";
        tbl->fn_memset4 = simd_memset4_rvv;
        tbl->fn_colorkey_copy32 = simd_colorkey_copy32_rvv;
        tbl->fn_audio_f32_to_s16 = simd_audio_f32_to_s16_rvv;
        tbl->fn_crc32 = simd_crc32_slice8;
    }
#endif
}

const SDL_SIMDDispatchTable *SDL_GetSIMDDispatchTable(void)
{
    const SDL_SIMDDispatchTable *tbl = (const SDL_SIMDDispatchTable *)SDL_AtomicLoadPtrAcquire(&g_simd_dispatch_ptr);
    if (tbl != NULL) {
        return tbl;
    }
    SDL_LockSpinlock(&g_simd_dispatch_lock);
    tbl = (const SDL_SIMDDispatchTable *)SDL_AtomicLoadPtrAcquire(&g_simd_dispatch_ptr);
    if (tbl == NULL) {
        SDL_SIMDDispatchTable *slot = &g_simd_dispatch_slots[g_simd_dispatch_slot_idx & (SDL_SIMD_DISPATCH_SLOTS - 1u)];
        g_simd_dispatch_slot_idx++;
        simd_select_dispatch_table(slot);
        SDL_SetAtomicPointer(&g_simd_dispatch_ptr, slot);
        tbl = slot;
    }
    SDL_UnlockSpinlock(&g_simd_dispatch_lock);
    return tbl;
}

void SDL_QuitSIMDDispatch(void)
{
    SDL_LockSpinlock(&g_simd_dispatch_lock);
    SDL_SetAtomicPointer(&g_simd_dispatch_ptr, NULL);
    SDL_UnlockSpinlock(&g_simd_dispatch_lock);
}

const char *SDL_GetSIMDDispatchBackend(void)
{
    return SDL_GetSIMDDispatchTable()->backend_name;
}

void SDL_SIMDDispatch_Memset4(Uint32 *dst, Uint32 val, size_t dwords)
{
    SDL_GetSIMDDispatchTable()->fn_memset4(dst, val, dwords);
}

void SDL_SIMDDispatch_SwizzleRGBA32(Uint8 *dst, const Uint8 *src, size_t num_pixels, const Uint8 map[4])
{
    SDL_GetSIMDDispatchTable()->fn_swizzle_rgba32(dst, src, num_pixels, map);
}

void SDL_SIMDDispatch_ColorKeyCopy32(Uint32 *dst, const Uint32 *src, size_t num_pixels, Uint32 colorkey, Uint32 mask)
{
    SDL_GetSIMDDispatchTable()->fn_colorkey_copy32(dst, src, num_pixels, colorkey, mask);
}

void SDL_SIMDDispatch_YUV420ToRGBA32Row(Uint8 *dst_rgba, const Uint8 *y_row, const Uint8 *u_row, const Uint8 *v_row, size_t width)
{
    SDL_GetSIMDDispatchTable()->fn_yuv420_to_rgba32_row(dst_rgba, y_row, u_row, v_row, width);
}

void SDL_SIMDDispatch_AudioF32ToS16(Sint16 *dst, const float *src, size_t num_samples)
{
    SDL_GetSIMDDispatchTable()->fn_audio_f32_to_s16(dst, src, num_samples);
}

Uint32 SDL_SIMDDispatch_CRC32(Uint32 crc, const Uint8 *data, size_t len)
{
    return SDL_GetSIMDDispatchTable()->fn_crc32(crc, data, len);
}

void SDL_SIMDDispatch_StreamCopy(void *dst, const void *src, size_t len)
{
    SDL_GetSIMDDispatchTable()->fn_stream_copy(dst, src, len);
}
