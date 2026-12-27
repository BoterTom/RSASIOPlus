#include "FirDispatch.h"
#if RS_FIR_DISPATCH
#include <immintrin.h>

// Each accumulator holds two stereo products. Double sums retain headroom.
template<bool fixed> static __forceinline void RunFir(const float* samples, const float* c0, const float* c1,
    float mix, unsigned taps, float& left, float& right)
{
    const auto weight = _mm256_set1_ps(mix);
    const auto even = _mm256_setr_epi32(0,0,1,1,2,2,3,3);
    const auto odd = _mm256_setr_epi32(4,4,5,5,6,6,7,7);
    __m256d a = _mm256_setzero_pd(), b = a, c = a, d = a;
    for (unsigned i = 0; i < taps-1; i += 8)
    {
        const auto x = _mm256_loadu_ps(c0+i);
        const auto coeff = fixed ? x : _mm256_add_ps(x, _mm256_mul_ps(weight, _mm256_sub_ps(_mm256_loadu_ps(c1+i), x)));
        const auto lo = _mm256_permutevar8x32_ps(coeff, even);
        const auto hi = _mm256_permutevar8x32_ps(coeff, odd);
        const float* s = samples + i*2;
        a = _mm256_add_pd(a, _mm256_mul_pd(_mm256_cvtps_pd(_mm_loadu_ps(s)), _mm256_cvtps_pd(_mm256_castps256_ps128(lo))));
        b = _mm256_add_pd(b, _mm256_mul_pd(_mm256_cvtps_pd(_mm_loadu_ps(s+4)), _mm256_cvtps_pd(_mm256_extractf128_ps(lo,1))));
        c = _mm256_add_pd(c, _mm256_mul_pd(_mm256_cvtps_pd(_mm_loadu_ps(s+8)), _mm256_cvtps_pd(_mm256_castps256_ps128(hi))));
        d = _mm256_add_pd(d, _mm256_mul_pd(_mm256_cvtps_pd(_mm_loadu_ps(s+12)), _mm256_cvtps_pd(_mm256_extractf128_ps(hi,1))));
    }
    const auto total = _mm256_add_pd(_mm256_add_pd(a,b), _mm256_add_pd(c,d));
    const auto pair = _mm_add_pd(_mm256_castpd256_pd128(total),_mm256_extractf128_pd(total,1));
    const unsigned end = taps - 1;
    const double tail = fixed ? c0[end] : c0[end] + mix*(c1[end]-c0[end]);
    left = float(_mm_cvtsd_f64(pair) + samples[2*end]*tail);
    right = float(_mm_cvtsd_f64(_mm_unpackhi_pd(pair,pair)) + samples[2*end+1]*tail);
}
void FirAvx2(const float* src, const float* a, const float* b, float mix, unsigned taps, float& l, float& r)
{
    if (b) RunFir<false>(src,a,b,mix,taps,l,r);
    else RunFir<true>(src,a,a,0,taps,l,r);
    _mm256_zeroupper();
}

// Keep the outer loop in the AVX translation unit. Windows are contiguous
// stereo frames, with the first sample at floor(phase + i * step).
void FirBlockAvx2(const float* src, double phase, double step, const float* coeff,
    unsigned taps, unsigned phases, float* dst, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; ++i, dst += 2)
    {
        const double position = phase + double(i) * step;
        const uint32_t first = uint32_t(position);
        const double p = (position - first) * phases;
        const unsigned index = unsigned(p);
        const float* row = coeff + index * taps;
        RunFir<false>(src + 2*first, row, row + taps, float(p-index), taps, dst[0], dst[1]);
    }
    _mm256_zeroupper();
}

// The packed mono ring needs only one filter sum. All banks have 8k+1 taps.
float FirMonoAvx2(const float* src, const float* coeff, unsigned taps)
{
    __m256d a = _mm256_setzero_pd(), b = a;
    const unsigned end = taps - 1;
    for (unsigned i = 0; i < end; i += 8)
    {
        const auto x = _mm256_cvtps_pd(_mm_loadu_ps(src+i));
        const auto y = _mm256_cvtps_pd(_mm_loadu_ps(src+i+4));
        a = _mm256_add_pd(a, _mm256_mul_pd(x, _mm256_cvtps_pd(_mm_loadu_ps(coeff+i))));
        b = _mm256_add_pd(b, _mm256_mul_pd(y, _mm256_cvtps_pd(_mm_loadu_ps(coeff+i+4))));
    }
    const auto total = _mm256_add_pd(a, b);
    const auto pair = _mm_add_pd(_mm256_castpd256_pd128(total), _mm256_extractf128_pd(total,1));
    const double sum = _mm_cvtsd_f64(pair) + _mm_cvtsd_f64(_mm_unpackhi_pd(pair,pair));
    const float result = float(sum + double(src[end]) * coeff[end]);
    _mm256_zeroupper();
    return result;
}

// Sum matching stereo pairs before multiplying by the symmetric coefficient.
static __forceinline __m256d FoldPair(const float* lo, const float* hi, __m128 c)
{
    const auto x = _mm_loadu_ps(hi);
    const auto a = _mm256_cvtps_pd(_mm_loadu_ps(lo));
    const auto b = _mm256_cvtps_pd(_mm_shuffle_ps(x,x,_MM_SHUFFLE(1,0,3,2)));
    return _mm256_mul_pd(_mm256_add_pd(a,b), _mm256_cvtps_pd(c));
}

void FirDecimateAvx2(const float* src, const float* coeff, unsigned mid, float& l, float& r)
{
    __m256d a = _mm256_setzero_pd(), b = a;
    for (unsigned i = 0; i < mid; i += 4)
    {
        const auto c = _mm_loadu_ps(coeff+i);
        const float* lo = src + 2*i;
        const float* hi = src + 2*(2*mid-i);
        a = _mm256_add_pd(a, FoldPair(lo, hi-2, _mm_unpacklo_ps(c,c)));
        b = _mm256_add_pd(b, FoldPair(lo+4, hi-6, _mm_unpackhi_ps(c,c)));
    }
    const auto total = _mm256_add_pd(a,b);
    const auto pair = _mm_add_pd(_mm256_castpd256_pd128(total), _mm256_extractf128_pd(total,1));
    l = float(_mm_cvtsd_f64(pair) + double(src[2*mid]) * coeff[mid]);
    r = float(_mm_cvtsd_f64(_mm_unpackhi_pd(pair,pair)) + double(src[2*mid+1]) * coeff[mid]);
    _mm256_zeroupper();
}
#endif
