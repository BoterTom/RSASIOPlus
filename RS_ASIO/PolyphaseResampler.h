#pragma once
#define RS_FIR_KAISER 1
#define RS_FIR_BLOCK 1

#include "FirDispatch.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif

#include <cstdint>
#include <memory>
#include <mutex>
#include <numeric>
#include <vector>

// One immutable bank per conversion. Only Initialize can allocate or lock.
class PolyphaseResampler
{
    struct Spec {
        unsigned taps, phases;
        double cutoff, beta;
        bool fixed;
        bool operator==(const Spec& b) const {
            return taps == b.taps && phases == b.phases && cutoff == b.cutoff &&
                   beta == b.beta && fixed == b.fixed;
        }
    };
    static double I0(double x)
    {
        double sum = 1, a = 1;
        for (int k=1; k<=32; ++k) {
            a *= x*x / (4*k*k);
            sum += a;
            if (a < 1e-16 * sum) break;
        }
        return sum;
    }
    struct Bank {
        Spec spec;
        std::vector<float> coeff;
        explicit Bank(Spec s) : spec(s), coeff(s.taps*(s.phases + !s.fixed))
        {
            if (s.fixed && s.phases == 1 && s.taps == 121 && s.cutoff == .5) {
                // Weighted Remez halfband, 96 -> 48 kHz only. Symmetric odd
                // offsets about tap 60. Passband weight 98 through 21 kHz,
                // 1 through 22 kHz. Exact unity DC after float rounding.
                static constexpr float odd[] = {
                    .3179380000f, -.1049916819f, .06182404608f, -.04292972386f,
                    .03214927018f, -.02507985942f, .02003286220f, -.01622184180f,
                    .01323323324f, -.01082735416f, .008857217617f, -.007225422654f,
                    .005866174586f, -.004730781075f, .003783876309f, -.002996366005f,
                    .002345922869f, -.001812347211f, .001379648689f, -.001032288652f,
                    .0007579550147f, -.0005441163084f, .0003811383795f, -.0002588984498f,
                    .0001700895373f, -.0001067686680f, .00006378212856f, -.00003518388985f,
                    .00001776287172f, -.000008345643437f
                };
                coeff[60] = .5f;
                for (unsigned i=0; i<30; ++i)
                    coeff[59-2*i] = coeff[61+2*i] = odd[i];
                return;
            }
            const double mid = s.taps/2;
            const double pi = 3.14159265358979323846;
            const double scale = 1 / I0(s.beta);
            for (unsigned p=0; p<s.phases; ++p) {
                float* row = coeff.data() + p*s.taps;
                double sum = 0;
                for (unsigned i=0; i<s.taps; ++i) {
                    const double x = i-mid-double(p)/s.phases;
                    if (std::abs(x) > mid) continue;
                    const double w = scale * I0(s.beta * std::sqrt(1 - (x/mid)*(x/mid)));
                    const double a = pi*s.cutoff*x;
                    const double c = s.cutoff*w*(a == 0 ? 1 : std::sin(a)/a);
                    row[i] = float(c);
                    sum += c;
                }
                const float inv = float(1/sum);
                for (unsigned i=0; i<s.taps; ++i) row[i] *= inv;
            }
            // The original decimator omitted these exact sinc zeros in its
            // hot loop. Make them explicit once, including for SIMD paths.
            if (s.fixed && s.phases == 1 && s.cutoff < 1) {
                const unsigned stride = unsigned(std::round(1/s.cutoff));
                if ((stride == 2 || stride == 4 || stride == 8) && s.cutoff*stride == 1) {
                    for (unsigned i = stride; i <= s.taps/2; i += stride)
                        coeff[s.taps/2 - i] = coeff[s.taps/2 + i] = 0.f;
                }
            }
            // Phase one is exactly phase zero advanced by one source frame.
            if (!s.fixed) std::copy_n(coeff.data(), s.taps-1, coeff.data()+s.phases*s.taps+1);
        }
    };
    static std::shared_ptr<const Bank> Acquire(Spec s)
    {
        static std::mutex lock;
        static std::array<std::weak_ptr<const Bank>, 8> cache;
        std::lock_guard<std::mutex> guard(lock);
        auto* slot = &cache.front();
        for (auto& ref : cache) {
            auto p = ref.lock();
            if (!p) slot = &ref;
            else if (p->spec == s) return p;
        }
        auto bank = std::make_shared<Bank>(s);
        *slot = bank;
        return bank;
    }

public:
    static constexpr unsigned PhaseCount = 256, MaxTaps = 641;
    // Continuous clock matching interpolates phase rows. For rational conversions
    // use only the actual phases if the reduced denominator is small.
    void Initialize(double ratio, bool allowAvx2 = true, unsigned phases = 0, unsigned dstRate = 48000)
    {
        const bool fixed = phases && phases <= 320;
        Spec s{81, fixed ? phases : PhaseCount, 1, 10.5, fixed};
        if (ratio > 1.000001) {
            if (std::abs(ratio - 160./147.) < 1e-7) {
                s.taps = 129; s.cutoff = 20970./24000.; s.beta = 8.8;
            } else {
                // Center the transition at target Nyquist. Frequencies that
                // fold into the 0..20 kHz band must lie beyond the stop edge.
                const unsigned width = dstRate >= 48000 ? 48 : 80;
                s.taps = (std::min)(MaxTaps, (std::max)(129u, 8u*unsigned(std::ceil(width*ratio/8))+1));
                s.cutoff = 1/ratio;
                s.beta = 9.5;
                if (dstRate < 44100) s.cutoff *= .94;
                if (fixed && phases == 1 && dstRate == 48000 && ratio == 2.) s.taps = 121;
            }
        }
        m_bank = Acquire(s);
        m_avx2 = allowAvx2 && SupportsAvx2();
    }
    bool IsInitialized() const { return !!m_bank; }
    unsigned Taps() const { return m_bank->spec.taps; }
    unsigned Delay() const { return Taps()/2; }
    bool Fixed() const { return m_bank->spec.fixed; }

    void Process(const float* input, double phase, float& l, float& r) const
    {
        if (!input || !m_bank || Fixed()) { l = r = 0; return; }
        const double p = (std::max)(0., (std::min)(phase, 0x1.fffffffffffffp-1))*PhaseCount;
        const unsigned index = unsigned(p);
        const float* row = m_bank->coeff.data() + index*Taps();
        Dot<false>(input, row, row+Taps(), float(p-index), l,r);
    }
    // Dynamic fractional-delay bank only. The caller supplies enough input
    // for Taps() + floor(phase + (frames - 1)*step) interleaved frames.
    void ProcessBlock(const float* input, double phase, double step, float* dstStereo, uint32_t frames) const
    {
        if (!frames) return;
        if (!input || !m_bank || Fixed()) {
            std::fill_n(dstStereo, 2*frames, 0.f);
            return;
        }
#if RS_FIR_DISPATCH
        if (m_avx2)
            return FirBlockAvx2(input, phase, step, m_bank->coeff.data(), Taps(), PhaseCount, dstStereo, frames);
#endif
        for (uint32_t i = 0; i < frames; ++i, dstStereo += 2) {
            const double position = phase + double(i)*step;
            const auto first = uint32_t(position);
            Process(input + 2*first, position-first, dstStereo[0], dstStereo[1]);
        }
    }
    // Fixed mono input uses one contiguous sample per frame, stereo uses two.
    void ProcessFixed(const float* input, unsigned phase, bool mono, float& l, float& r) const
    {
        const auto& s = m_bank->spec;
        if (!phase && s.cutoff == 1) {
            l = input[mono ? s.taps/2 : s.taps-1]; r = mono ? l : input[s.taps]; return;
        }
        const float* row = m_bank->coeff.data() + phase*s.taps;
        if (mono) {
#if RS_FIR_DISPATCH
            if (m_avx2) { l=r=FirMonoAvx2(input,row,s.taps); return; }
#endif
            unsigned i = 0;
            double sum = 0;
#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
            __m128d lo = _mm_setzero_pd(), hi = lo;
            for (; i+4<=s.taps; i+=4) {
                const __m128 x = _mm_loadu_ps(input+i), c = _mm_loadu_ps(row+i);
                lo = _mm_add_pd(lo, _mm_mul_pd(_mm_cvtps_pd(x), _mm_cvtps_pd(c)));
                hi = _mm_add_pd(hi, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(x,x)),
                                                _mm_cvtps_pd(_mm_movehl_ps(c,c))));
            }
            const auto pair = _mm_add_pd(lo, hi);
            sum = _mm_cvtsd_f64(pair) + _mm_cvtsd_f64(_mm_unpackhi_pd(pair,pair));
#endif
            for (; i<s.taps; ++i) sum += double(input[i])*row[i];
            l=r=float(sum);
        } else if (s.phases == 1) {
            const unsigned mid = s.taps/2;
#if RS_FIR_DISPATCH
            if (m_avx2) return FirDecimateAvx2(input, row, mid, l, r);
#endif
            double a = double(input[2*mid])*row[mid], b = double(input[2*mid+1])*row[mid];
            for (unsigned i=1; i<=mid; ++i) {
                if (row[mid-i] == 0) continue;
                const unsigned x = 2*(mid-i), y = 2*(mid+i);
                a += (double(input[x])+input[y])*row[mid-i];
                b += (double(input[x+1])+input[y+1])*row[mid-i];
            }
            l=float(a); r=float(b);
        } else Dot<true>(input,row,row,0,l,r);
    }
private:
    std::shared_ptr<const Bank> m_bank;
    bool m_avx2 = false;
    template<bool fixed>
    void Dot(const float* interleavedWindow, const float* c0, const float* c1,
             float phaseBlend, float& left, float& right) const
    {
        const unsigned taps = Taps();
#if RS_FIR_DISPATCH
        if (m_avx2) return FirAvx2(interleavedWindow, c0, fixed ? nullptr : c1, phaseBlend, taps, left, right);
#endif
#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        // Accumulate left and right in parallel, preserving tap order and precision.
        __m128d sum = _mm_setzero_pd();
        const __m128 blend = _mm_set1_ps(phaseBlend);
        std::size_t tap = 0;
        for (; tap + 4 <= taps; tap += 4)
        {
            // Interpolate four coefficients together. Keep the same sequential
            // double-precision accumulation for each stereo channel.
            const __m128 a = _mm_loadu_ps(c0 + tap);
            const __m128 b = fixed ? a : _mm_loadu_ps(c1 + tap);
            const __m128 c = fixed ? a : _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), blend));
            const __m128 x = _mm_loadu_ps(interleavedWindow + 2 * tap);
            const __m128 y = _mm_loadu_ps(interleavedWindow + 2 * tap + 4);
            const __m128d lo = _mm_cvtps_pd(c);
            const __m128d hi = _mm_cvtps_pd(_mm_movehl_ps(c, c));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(x), _mm_unpacklo_pd(lo, lo)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(x, x)), _mm_unpackhi_pd(lo, lo)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(y), _mm_unpacklo_pd(hi, hi)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(y, y)), _mm_unpackhi_pd(hi, hi)));
        }
        for (; tap < taps; ++tap)
        {
            const float coefficient = fixed ? c0[tap] : c0[tap] + (c1[tap] - c0[tap]) * phaseBlend;
            const __m128 pair = _mm_loadl_pi(_mm_setzero_ps(),
                reinterpret_cast<const __m64*>(interleavedWindow + 2 * tap));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(pair), _mm_set1_pd(coefficient)));
        }
        left = (float)_mm_cvtsd_f64(sum);
        right = (float)_mm_cvtsd_f64(_mm_unpackhi_pd(sum, sum));
#else
        double accumLeft = 0.0;
        double accumRight = 0.0;
        for (std::size_t tap = 0; tap < taps; ++tap)
        {
            const float coefficient = fixed ? c0[tap] : c0[tap] + (c1[tap] - c0[tap]) * phaseBlend;
            accumLeft += (double)interleavedWindow[tap * 2] * coefficient;
            accumRight += (double)interleavedWindow[tap * 2 + 1] * coefficient;
        }
        left = (float)accumLeft;
        right = (float)accumRight;
#endif
    }

};
