#pragma once
#include <cstddef>
#include <cstdint>
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#define RS_FIR_DISPATCH 1
// Keep AVX code in its own translation unit. Never execute XGETBV before OSXSAVE.
inline bool HasOsAvx2()
{
    int cpu[4]{};
    __cpuid(cpu, 0);
    if (cpu[0] < 7) return false;
    __cpuidex(cpu, 1, 0);
    constexpr int required = (1 << 27) | (1 << 28);
    if ((cpu[2] & required) != required || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(cpu, 7, 0);
    return (cpu[1] & (1 << 5)) != 0;
}
inline bool SupportsAvx2()
{
    static const bool available = HasOsAvx2();
    return available;
}
// Call with separate buffers of at least 8 frames.
void RenderAvx2(const float* src, void* left, void* right,
    unsigned frames, float gain, bool integer);
void CaptureAvx2(const void* src, float* dst, unsigned frames, float gain, bool integer);
void FirAvx2(const float* samples, const float* c0, const float* c1,
    float mix, unsigned taps, float& left, float& right);
void FirBlockAvx2(const float* samples, double phase, double step, const float* coeff,
    unsigned taps, unsigned phases, float* dst, uint32_t frames);
float FirMonoAvx2(const float* samples, const float* coefficients, unsigned taps);
void FirDecimateAvx2(const float* samples, const float* coefficients, unsigned mid,
    float& left, float& right);
#else
#define RS_FIR_DISPATCH 0
inline bool SupportsAvx2() { return false; }
#endif
