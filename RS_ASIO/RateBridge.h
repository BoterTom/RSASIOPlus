#pragma once
#include "PolyphaseResampler.h"
#include <vector>
#include <cstdint>
#include <cstring>

// Single-threaded causal converter. Mirror only the first Taps()-1 frames
// so every FIR window stays contiguous. Phase is a fraction of a source frame.
class RateBridge
{
public:
    RateBridge(uint32_t inRate, uint32_t outRate, uint32_t maxBlock, bool mono = false)
        : m_inRate(inRate), m_outRate(outRate), m_mono(mono)
    {
        const auto divisor = std::gcd(inRate, outRate);
        m_inRate /= divisor;
        m_outRate /= divisor;
        // Needed() must cover both the last sample read and the source
        // frames advanced. With a sub-frame step the read can be ahead.
        m_readAhead = m_outRate > m_inRate ? m_outRate - m_inRate : 0;
        m_fir.Initialize(double(inRate)/outRate, true, m_outRate, outRate);
        m_channels = mono && m_fir.Fixed() ? 1u : 2u;
        m_history = m_fir.Taps()-1;
        m_scale = 1.0/m_outRate;
        uint32_t capacity = 256;
        while (capacity < 4 * maxBlock + 2 * m_fir.Taps()) capacity *= 2;
        m_mask = capacity - 1;
        m_data.resize(m_channels * (capacity + m_history));
    }

    void Reset()
    {
        m_read = m_count = m_phase = 0;
        // The only part accessible before the next Append is the past.
        std::fill_n(m_data.data() + m_channels*(m_mask+1-m_history), m_channels*m_history, 0.f);
    }

    // Advance the timeline over missing capture frames without synthesizing
    // samples or resetting the fractional position at every discontinuity.
    uint64_t SkipInput(uint64_t frames)
    {
        const uint64_t end = (frames + m_count) * m_outRate;
        const uint64_t skipped = end <= m_phase ? 0 : (end - m_phase + m_inRate - 1) / m_inRate;
        const uint32_t phase = uint32_t(m_phase + skipped * m_inRate - end);
        Reset();
        m_phase = phase;
        return skipped;
    }

    unsigned Delay() const { return m_fir.Delay(); }
    uint32_t Available() const { return m_count; }
    // Source-frame position of the next output relative to the next Append.
    double NextInputOffset() const { return m_phase*m_scale - m_count; }
    uint32_t Needed(uint32_t outputs) const
    {
        if (!outputs) return 0;
        return uint32_t((uint64_t(outputs) * m_inRate + m_phase + m_readAhead) / m_outRate);
    }

    // A mono bridge takes and returns one contiguous sample per frame.
    bool Append(const float* src, uint32_t n)
    {
        const uint32_t capacity = m_mask + 1;
        if (n > capacity - m_fir.Taps() - m_count) return false;
        uint32_t pos = (m_read + m_count) & m_mask;
        m_count += n;
        while (n)
        {
            const uint32_t block = (std::min)(n, capacity - pos);
            float* dst = m_data.data() + m_channels * pos;
            const size_t bytes = m_channels * block * sizeof(float);
            if (!src) std::memset(dst, 0, bytes);
            else {
                if (m_mono && m_channels == 2) {
                    // Only the general, interpolated FIR needs stereo input.
                    for (uint32_t i = 0; i < block; ++i) dst[2*i] = dst[2*i+1] = src[i];
                } else std::memcpy(dst, src, bytes);
                src += (m_mono ? 1 : 2) * block;
            }
            if (pos < m_history) {
                const auto mirror = (std::min)(block, m_history-pos);
                std::memcpy(dst + m_channels*capacity, dst, m_channels*mirror*sizeof(float));
            }
            n -= block;
            pos = 0;
        }
        return true;
    }

    uint32_t Produce(float* dst, uint32_t limit, uint32_t& consumed)
    {
        uint32_t done = 0;
        const uint32_t initial = m_count;
        // Finish any downsampling stride that crossed the previous block boundary.
        while (m_phase >= m_outRate && m_count)
        {
            m_phase -= m_outRate;
            m_read = (m_read + 1) & m_mask;
            --m_count;
        }
        while (done < limit && m_count)
        {
            const uint32_t start = (m_read - m_history) & m_mask;
            const float* input = m_data.data() + m_channels*start;
            float unused;
            float& right = m_mono ? unused : dst[1];
            if (m_fir.Fixed()) m_fir.ProcessFixed(input, m_phase, m_mono, dst[0], right);
            else m_fir.Process(input, m_phase*m_scale, dst[0], right);
            ++done;
            dst += m_mono ? 1 : 2;
            m_phase += m_inRate;
            while (m_phase >= m_outRate && m_count)
            {
                m_phase -= m_outRate;
                m_read = (m_read + 1) & m_mask;
                --m_count;
            }
        }
        consumed = initial - m_count;
        return done;
    }

private:
    uint32_t m_inRate, m_outRate, m_readAhead, m_mask, m_read = 0, m_count = 0, m_phase = 0;
    uint32_t m_channels, m_history;
    bool m_mono;
    double m_scale;
    std::vector<float> m_data;
    PolyphaseResampler m_fir;
};
