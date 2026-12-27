#pragma once

#include <atomic>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <cstring>

// Single-producer/single-consumer stereo float ring buffer.
// The producer publishes completed game blocks. The consumer is the
// independent WASAPI render thread. No locks or allocations are used by Write.
class AudioRingBuffer
{
public:
	bool Initialize(uint32_t capacityFrames, bool countDrops = true)
	{
		m_countDrops = countDrops;
		if (capacityFrames < 2)
			capacityFrames = 2;

		// Keep memory bounded even if a driver reports an unusual sample rate
		// or callback size. 2^20 stereo frames is 8 MiB of float storage.
		const uint32_t maxCapacityFrames = 1u << 20;
		if (capacityFrames > maxCapacityFrames)
			capacityFrames = maxCapacityFrames;

		uint32_t roundedCapacity = 1;
		while (roundedCapacity < capacityFrames)
			roundedCapacity <<= 1;

		try
		{
			m_data.resize((size_t)roundedCapacity * 2);
		}
		catch (...)
		{
			m_data.clear();
			m_capacityFrames = 0;
			return false;
		}

		m_capacityFrames = roundedCapacity;
		m_droppedFrames.store(0, std::memory_order_relaxed);
		Reset();
		return true;
	}

	void Reset()
	{
		m_readFrame.store(0, std::memory_order_relaxed);
		m_writeFrame.store(0, std::memory_order_relaxed);
		m_droppedFrames.store(0, std::memory_order_relaxed);
	}

	bool WriteStereo(const float* interleaved, uint32_t frames, uint16_t sourceChannels)
	{
		if (!interleaved || frames == 0 || sourceChannels == 0 || m_capacityFrames == 0)
			return false;

		const uint32_t writeFrame = m_writeFrame.load(std::memory_order_relaxed);
		const uint32_t readFrame = m_readFrame.load(std::memory_order_acquire);
		const uint32_t queuedFrames = writeFrame - readFrame;
		if (frames > m_capacityFrames || frames > m_capacityFrames - queuedFrames)
		{
			if (m_countDrops) m_droppedFrames.fetch_add(frames, std::memory_order_relaxed);
			return false;
		}

		const uint32_t writeOffset = writeFrame & (m_capacityFrames - 1);
		const uint32_t firstFrames = (std::min)(frames, m_capacityFrames - writeOffset);
		if (sourceChannels == 2)
		{
			// The common stereo path is a pair of contiguous copies, even when the
			// write wraps around the end of the ring.
			memcpy(m_data.data() + (size_t)writeOffset * 2, interleaved,
				(size_t)firstFrames * 2 * sizeof(float));
			if (frames > firstFrames)
				memcpy(m_data.data(), interleaved + (size_t)firstFrames * 2,
					(size_t)(frames - firstFrames) * 2 * sizeof(float));
		}
		else
		{
			for (uint32_t i = 0; i < frames; ++i)
			{
				const uint32_t dst = ((writeFrame + i) & (m_capacityFrames - 1)) * 2;
				const size_t source = (size_t)i * sourceChannels;
				const float left = interleaved[source];
				const float right = sourceChannels == 1 ? left : interleaved[source + 1];
				m_data[dst] = left;
				m_data[dst + 1] = right;
			}
		}

		m_writeFrame.store(writeFrame + frames, std::memory_order_release);
		return true;
	}

	// Consumer-only recovery: discard stale queued frames after a long worker
	// stall so the stream returns to its low-latency target instead of playing
	// an old backlog. This must only be called by the ring's consumer thread.
	uint32_t DiscardFrames(uint32_t frames)
	{
		const uint32_t readFrame = m_readFrame.load(std::memory_order_relaxed);
		const uint32_t writeFrame = m_writeFrame.load(std::memory_order_acquire);
		const uint32_t available = writeFrame - readFrame;
		const uint32_t discarded = (std::min)(frames, available);
		m_readFrame.store(readFrame + discarded, std::memory_order_release);
		return discarded;
	}

	// Consumer holds one snapshot per render block. Publish consumed slots together.
	void BeginRead()
	{
		m_cursor = m_readFrame.load(std::memory_order_relaxed);
		m_end = m_writeFrame.load(std::memory_order_acquire);
	}

	void EndRead() { m_readFrame.store(m_cursor, std::memory_order_release); }
	uint32_t ReadRemaining() const { return m_end - m_cursor; }
	uint32_t WritePosition() const { return m_writeFrame.load(std::memory_order_acquire); }

	const float* ReadSpan(uint32_t& frames)
    {
        const auto pos = m_cursor & (m_capacityFrames-1);
        frames = (std::min)(frames, (std::min)(m_end-m_cursor,m_capacityFrames-pos));
        m_cursor += frames;
        return m_data.data()+2*pos;
    }

    bool ReadNext(float& left, float& right)
	{
		if (m_cursor == m_end)
		{
			m_end = m_writeFrame.load(std::memory_order_acquire);
			if (m_cursor == m_end) return false;
		}
		const size_t i = (m_cursor++ & (m_capacityFrames - 1)) * 2;
		left = m_data[i];
		right = m_data[i + 1];
		return true;
	}

	bool TryReadFrame(float& left, float& right)
	{
		BeginRead();
		const bool read = ReadNext(left, right);
		EndRead();
		return read;
	}

	uint32_t GetDroppedFrames() const
	{
		return m_droppedFrames.load(std::memory_order_relaxed);
	}

	uint32_t GetCapacityFrames() const { return m_capacityFrames; }

	uint32_t GetAvailableFrames() const
	{
		const uint32_t writeFrame = m_writeFrame.load(std::memory_order_acquire);
		const uint32_t readFrame = m_readFrame.load(std::memory_order_acquire);
		return writeFrame - readFrame;
	}

private:
	std::vector<float> m_data;
	uint32_t m_capacityFrames = 0;
	uint32_t m_cursor = 0, m_end = 0;

	// Separate producer and consumer indices to reduce cache-line ping-pong.
	alignas(64) std::atomic<uint32_t> m_readFrame{ 0 };
	alignas(64) std::atomic<uint32_t> m_writeFrame{ 0 };
	bool m_countDrops = true;
	alignas(64) std::atomic<uint32_t> m_droppedFrames{ 0 };
};
