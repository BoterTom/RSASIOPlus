#pragma once
#include "PolyphaseResampler.h"
#include <vector>
#include <cstdint>
#include <cstring>

// Single-threaded, causal stereo converter. A mirrored ring keeps the history
// contiguous even across wrap. The phase is an integer fraction of a source frame.
class RateBridge
{
public:
    RateBridge(uint32_t inRate, uint32_t outRate, uint32_t maxBlock)
        : m_inRate(inRate), m_outRate(outRate)
    {
        uint32_t capacity = 256;
        while (capacity < 4 * maxBlock + 2 * PolyphaseResampler::TapCount) capacity *= 2;
        m_mask = capacity - 1;
        m_data.resize(4 * capacity);
        m_fir.Initialize(double(inRate) / outRate);
    }

    void Reset()
    {
        m_read = m_count = m_phase = 0;
        std::fill(m_data.begin(), m_data.end(), 0.f);
    }

    uint32_t Available() const { return m_count; }
    const float* Front() const { return m_data.data() + 2 * m_read; }
    uint32_t Needed(uint32_t outputs) const
    {
        if (!outputs) return 0;
        const uint64_t end = uint64_t(outputs) * m_inRate + m_phase;
        // A sub-frame step may read one more frame than it consumes.
        return (std::max)(uint32_t(end / m_outRate), uint32_t((end - m_inRate) / m_outRate + 1));
    }

    void Append(const float* src, uint32_t n)
    {
        const uint32_t capacity = m_mask + 1;
        if (n + m_count > capacity - PolyphaseResampler::TapCount) return;
        uint32_t pos = (m_read + m_count) & m_mask;
        m_count += n;
        while (n)
        {
            const uint32_t block = (std::min)(n, capacity - pos);
            float* dst = m_data.data() + 2 * pos;
            const size_t bytes = 2 * block * sizeof(float);
            if (src) { std::memcpy(dst, src, bytes); src += 2 * block; }
            else std::memset(dst, 0, bytes);
            std::memcpy(dst + 2 * capacity, dst, bytes);
            n -= block;
            pos = 0;
        }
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
        const double scale = 1.0 / m_outRate;
        while (done < limit && m_count)
        {
            const uint32_t start = (m_read - uint32_t(PolyphaseResampler::TapCount - 1)) & m_mask;
            m_fir.Process(m_data.data() + 2 * start, m_phase * scale, dst[0], dst[1]);
            ++done;
            dst += 2;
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
    uint32_t m_inRate, m_outRate, m_mask, m_read = 0, m_count = 0, m_phase = 0;
    std::vector<float> m_data;
    PolyphaseResampler m_fir;
};
