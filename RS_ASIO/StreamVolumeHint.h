#pragma once
#include <array>
#include <atomic>
#include <cstdint>

// Input and output can use different ASIO hosts. Each stream snapshots the
// counters at Start, so it never owns or calls into another audio client.
struct StreamVolumeHint
{
    inline static std::array<std::atomic<uint32_t>, 3> writes{};
    std::array<uint32_t, writes.size()> baseline{};

    void Begin()
    {
        for (size_t i = 0; i < writes.size(); ++i)
            baseline[i] = writes[i].load(std::memory_order_relaxed);
    }

    bool Ready() const
    {
        for (size_t i = 0; i < writes.size(); ++i)
            if (writes[i].load(std::memory_order_relaxed) - baseline[i] >= 2)
                return true;
        return false;
    }
};
