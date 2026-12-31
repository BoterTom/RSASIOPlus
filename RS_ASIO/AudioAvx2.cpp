#include "FirDispatch.h"
#if RS_FIR_DISPATCH
#include <immintrin.h>

namespace
{
    inline __m256 finiteSamples(__m256 x)
    {
        const auto bits = _mm256_castps_si256(x);
        const auto absBits = _mm256_and_si256(bits, _mm256_set1_epi32(0x7fffffff));
        const auto valid = _mm256_cmpgt_epi32(_mm256_set1_epi32(0x7f800000), absBits);
        return _mm256_and_ps(x, _mm256_castsi256_ps(valid));
    }

    // Match std::round (ties away from zero) without changing MXCSR.
    inline __m256i pcm32(__m256 x)
    {
        const auto one = _mm256_set1_ps(1.f);
        const auto high = _mm256_cmp_ps(x, one, _CMP_GE_OQ);
        x = _mm256_andnot_ps(high, _mm256_max_ps(x, _mm256_set1_ps(-1.f)));
        const auto scaled = _mm256_mul_ps(x, _mm256_set1_ps(2147483648.f));
        const auto whole = _mm256_cvttps_epi32(scaled);
        const auto frac = _mm256_sub_ps(scaled, _mm256_cvtepi32_ps(whole));
        // |frac| < 1. Truncating twice the fraction gives exactly -1, 0 or +1.
        const auto delta = _mm256_cvttps_epi32(_mm256_add_ps(frac, frac));
        const auto saturated = _mm256_srli_epi32(_mm256_castps_si256(high), 1);
        return _mm256_or_si256(_mm256_add_epi32(whole, delta), saturated);
    }

    // Independent buffers, >=8 frames. The last window may overlap its predecessor.
    template<bool integer>
    void render(const float* src, void* left, void* right, unsigned n, float gain)
    {
        const auto volume = _mm256_set1_ps(gain);
        for (unsigned i = 0;; i += 8)
        {
            if (i > n - 8) i = n - 8;
            auto a = finiteSamples(_mm256_loadu_ps(src + 2*i));
            auto b = finiteSamples(_mm256_loadu_ps(src + 2*i + 8));
            if (gain != 1.f)
            {
                a = _mm256_mul_ps(a, volume);
                b = _mm256_mul_ps(b, volume);
                if (gain > 1.f || gain < -1.f)
                {
                    a = finiteSamples(a);
                    b = finiteSamples(b);
                }
            }
            const auto lo = _mm256_permute2f128_ps(a,b,0x20);
            const auto hi = _mm256_permute2f128_ps(a,b,0x31);
            const auto l = _mm256_shuffle_ps(lo,hi,0x88);
            const auto r = _mm256_shuffle_ps(lo,hi,0xdd);
            if constexpr (integer)
            {
                _mm256_storeu_si256((__m256i*)((int*)left+i), pcm32(l));
                _mm256_storeu_si256((__m256i*)((int*)right+i), pcm32(r));
            }
            else
            {
                _mm256_storeu_ps((float*)left+i,l);
                _mm256_storeu_ps((float*)right+i,r);
            }
            if (i == n - 8) break;
        }
    }
}

void RenderAvx2(const float* src, void* left, void* right,
    unsigned frames, float gain, bool integer)
{
    if (integer) render<true>(src,left,right,frames,gain);
    else render<false>(src,left,right,frames,gain);
    _mm256_zeroupper();
}

void CaptureAvx2(const void* src, float* dst, unsigned n, float gain, bool integer)
{
    // Integer conversion cannot overflow at a finite gain. Multiplying by
    // 2^-31 is exact unless it pushes the gain into the subnormal range.
    const bool fold = integer && (gain == 0.f || gain >= 0x1p-95f);
    const auto volume = _mm256_set1_ps(fold ? gain * 0x1p-31f : gain);
    for (unsigned i = 0;; i += 8)
    {
        if (i > n - 8) i = n - 8;
        __m256 x;
        if (integer)
        {
            x = _mm256_cvtepi32_ps(_mm256_loadu_si256((const __m256i*)((const int*)src+i)));
            if (!fold) x = _mm256_mul_ps(x, _mm256_set1_ps(0x1p-31f));
            x = _mm256_mul_ps(x, volume);
        }
        else
        {
            x = finiteSamples(_mm256_loadu_ps((const float*)src+i));
            if (gain != 1.f) x = _mm256_mul_ps(x, volume);
            if (gain > 1.f || gain < -1.f) x = finiteSamples(x);
        }
        _mm256_storeu_ps(dst+i, x);
        if (i == n - 8) break;
    }
    _mm256_zeroupper();
}
#endif
