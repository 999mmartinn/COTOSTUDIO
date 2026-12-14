#pragma once
#include <algorithm>
#include <atomic>

// Local transport optimisation. Never stored in a song or sent to a peer.
// The audio thread owns all history. The UI only reads the last block's flag.
namespace quiet
{
    inline std::atomic<bool> enabled { true };

    inline bool silent (const float* data, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
            if (data[i] != 0.0f)
                return false;
        return true;
    }

    // Only the samples overwritten in this block. A full history scan at
    // a block boundary could itself cause a dropout with long delay lines.
    inline bool writesSilent (const float* data, int size, int next, int n) noexcept
    {
        if (n >= size)
            return silent (data, size);
        if (n <= next)
            return silent (data + next - n, n);
        return silent (data, next) && silent (data + size - (n - next), n - next);
    }

    struct History
    {
        int remaining = 0;
        bool empty() const noexcept { return remaining == 0; }
        void wrote (bool zeros, int size, int n) noexcept
        {
            remaining = zeros ? std::max (0, remaining - n) : size;
        }
    };

    class Activity
    {
    public:
        bool sleeping() const noexcept { return asleep.load (std::memory_order_relaxed); }

    protected:
        std::atomic<bool> asleep { false };
        bool canSkip (bool empty, float* const* data, int channels, int n) noexcept
        {
            bool skip = empty && enabled.load (std::memory_order_relaxed);
            for (int c = 0; skip && c < channels; ++c)
                skip = silent (data[c], n);
            asleep.store (skip, std::memory_order_relaxed);
            return skip;
        }
    };
}
