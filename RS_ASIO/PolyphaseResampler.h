#pragma once
#define RS_FIR_KAISER 1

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
        if (!input || !m_bank) { l = r = 0; return; }
        const double p = (std::max)(0., (std::min)(phase, 0.999999999))*PhaseCount;
        const unsigned index = unsigned(p);
        const float* row = m_bank->coeff.data() + index*Taps();
        Dot<false>(input, row, row+Taps(), float(p-index), l,r);
    }
    void ProcessFixed(const float* input, unsigned phase, bool mono, float& l, float& r) const
    {
        const auto& s = m_bank->spec;
        if (!phase && s.cutoff == 1) {
            l = input[s.taps-1]; r = mono ? l : input[s.taps]; return;
        }
        const float* row = m_bank->coeff.data() + phase*s.taps;
        if (!phase && s.phases == 1) {
            // Integer decimation: fold symmetric pairs and skip exact sinc zeros.
            const unsigned stride = unsigned(std::round(1/s.cutoff));
            const unsigned mid = s.taps/2;
            double a = double(input[2*mid])*row[mid], b = double(input[2*mid+1])*row[mid];
            for (unsigned i=1; i<=mid; ++i) {
                if ((stride == 2 || stride == 4 || stride == 8) && (i & (stride-1)) == 0 && s.cutoff*stride == 1) continue;
                const unsigned x = 2*(mid-i), y = 2*(mid+i);
                a += (double(input[x])+input[y])*row[mid-i];
                if (!mono) b += (double(input[x+1])+input[y+1])*row[mid-i];
            }
            l=float(a); r=mono?l:float(b);
        } else if (mono) {
            double sum = 0;
            for (unsigned i=0; i<s.taps; ++i) sum += double(input[2*i])*row[i];
            l=r=float(sum);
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
