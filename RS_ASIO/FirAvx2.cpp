#include "FirDispatch.h"
#if RS_FIR_DISPATCH
#include <immintrin.h>

// Each accumulator holds two stereo products. Double sums retain headroom.
template<bool fixed> static void RunFir(const float* samples, const float* c0, const float* c1,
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
#endif
