#pragma once

#include "FirDispatch.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif

// Allocation-free 129-tap polyphase windowed-sinc resampler for interleaved stereo.
// Coefficients are prepared before WASAPI playback starts; Process() is RT-safe.
class PolyphaseResampler
{
public:
    static constexpr std::size_t TapCount = 129;
    // Linear interpolation between these phases keeps the table compact while
    // avoiding a visible phase grid in the rendered audio.
    static constexpr std::size_t PhaseCount = 256;

    void Initialize(double sourceFramesPerOutputFrame, bool allowAvx2 = true)
    {
        m_avx2 = allowAvx2 && SupportsAvx2();
        const double ratio = (std::max)(0.000001, sourceFramesPerOutputFrame);
        // Limit bandwidth only when downsampling. At unity/upsampling, preserve
        // the full source Nyquist band.
        const double cutoff = ratio > 1.000001 ? 0.94 / ratio : 1.0;
        if (m_initialized && m_cutoff == cutoff) return;
        m_cutoff = cutoff;
        std::array<double, TapCount> window;
        for (std::size_t tap = 0; tap < TapCount; ++tap)
        {
            const double pos = (double)tap / (double)(TapCount - 1);
            window[tap] = 0.42 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * pos)
                + 0.08 * std::cos(4.0 * 3.14159265358979323846 * pos);
        }
        for (std::size_t phase = 0; phase <= PhaseCount; ++phase)
        {
            const double fraction = (double)phase / (double)PhaseCount;
            double sum = 0.0;
            for (std::size_t tap = 0; tap < TapCount; ++tap)
            {
                const double offset = (double)((int)tap - (int)(TapCount / 2));
                const double x = offset - fraction;
                const double argument = cutoff * x;
                const double sinc = std::fabs(argument) < 1.0e-12
                    ? 1.0
                    : std::sin(3.14159265358979323846 * argument) /
                        (3.14159265358979323846 * argument);
                const double coefficient = cutoff * sinc * window[tap];
                m_coefficients[phase * TapCount + tap] = (float)coefficient;
                sum += coefficient;
            }

            if (std::fabs(sum) > 1.0e-15)
            {
                const float inverseSum = (float)(1.0 / sum);
                for (std::size_t tap = 0; tap < TapCount; ++tap)
                    m_coefficients[phase * TapCount + tap] *= inverseSum;
            }
        }
        m_initialized = true;
    }

    void Process(const float* interleavedWindow, double fractionalPhase, float& left, float& right) const
    {
        left = 0.0f;
        right = 0.0f;
        if (!m_initialized || !interleavedWindow)
            return;

        const double phase = (std::max)(0.0, (std::min)(fractionalPhase, 0.999999999));
        const double scaledPhase = phase * (double)PhaseCount;
        const std::size_t phaseIndex = (std::min)(PhaseCount - 1, (std::size_t)scaledPhase);
        const float phaseBlend = (float)(scaledPhase - (double)phaseIndex);
        const float* c0 = m_coefficients.data() + phaseIndex * TapCount;
        const float* c1 = c0 + TapCount;
#if RS_FIR_DISPATCH
        static_assert(TapCount == 129);
        if (m_avx2) return FirAvx2(interleavedWindow, c0, c1, phaseBlend, left, right);
#endif

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        // Accumulate left and right in parallel, preserving tap order and precision.
        __m128d sum = _mm_setzero_pd();
        const __m128 blend = _mm_set1_ps(phaseBlend);
        std::size_t tap = 0;
        for (; tap + 4 <= TapCount; tap += 4)
        {
            // Interpolate four coefficients together. Keep the same sequential
            // double-precision accumulation for each stereo channel.
            const __m128 a = _mm_loadu_ps(c0 + tap);
            const __m128 b = _mm_loadu_ps(c1 + tap);
            const __m128 c = _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), blend));
            const __m128 x = _mm_loadu_ps(interleavedWindow + 2 * tap);
            const __m128 y = _mm_loadu_ps(interleavedWindow + 2 * tap + 4);
            const __m128d lo = _mm_cvtps_pd(c);
            const __m128d hi = _mm_cvtps_pd(_mm_movehl_ps(c, c));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(x), _mm_unpacklo_pd(lo, lo)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(x, x)), _mm_unpackhi_pd(lo, lo)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(y), _mm_unpacklo_pd(hi, hi)));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(y, y)), _mm_unpackhi_pd(hi, hi)));
        }
        for (; tap < TapCount; ++tap)
        {
            const float coefficient = c0[tap] + (c1[tap] - c0[tap]) * phaseBlend;
            const __m128 pair = _mm_loadl_pi(_mm_setzero_ps(),
                reinterpret_cast<const __m64*>(interleavedWindow + 2 * tap));
            sum = _mm_add_pd(sum, _mm_mul_pd(_mm_cvtps_pd(pair), _mm_set1_pd(coefficient)));
        }
        left = (float)_mm_cvtsd_f64(sum);
        right = (float)_mm_cvtsd_f64(_mm_unpackhi_pd(sum, sum));
#else
        double accumLeft = 0.0;
        double accumRight = 0.0;
        for (std::size_t tap = 0; tap < TapCount; ++tap)
        {
            const float coefficient = c0[tap] + (c1[tap] - c0[tap]) * phaseBlend;
            accumLeft += (double)interleavedWindow[tap * 2] * coefficient;
            accumRight += (double)interleavedWindow[tap * 2 + 1] * coefficient;
        }
        left = (float)accumLeft;
        right = (float)accumRight;
#endif
    }

    bool IsInitialized() const { return m_initialized; }

private:
    std::array<float, (PhaseCount + 1) * TapCount> m_coefficients{};
    double m_cutoff = 0.0;
    bool m_avx2 = false;
    bool m_initialized = false;
};
