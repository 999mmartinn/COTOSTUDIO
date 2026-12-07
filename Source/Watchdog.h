#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <thread>

namespace recovery
{
    /** A stall is a period without a message-thread heartbeat, not a diagnosis. */
    class Watchdog
    {
    public:
        using Clock = std::chrono::steady_clock;
        using Duration = std::chrono::milliseconds;

        struct Report
        {
            Duration duration;
            bool recovered;
            bool first;
        };

        // This part has no threads or wall clock, so suspend and delayed samples
        // can be exercised deterministically.
        class Monitor
        {
        public:
            Monitor (Clock::time_point started, Duration threshold, Duration reportInterval, Duration maxSampleGap);
            std::optional<Report> sample (Clock::time_point now, std::uint64_t heartbeat);

            /** The longest continuous silence seen so far (suspended periods excluded). */
            Duration peakSilence() const noexcept { return peak; }

        private:
            Clock::time_point previous;
            const Duration threshold, reportInterval, maxSampleGap;
            Duration silence {}, lastReport {}, peak {};
            std::uint64_t lastHeartbeat = 0;
            bool reported = false;
        };

        struct Options
        {
            Duration sampleInterval { 500 };
            // Measured: an idle session never exceeds 0.5 s and opening a project with two bridged
            // plugins peaked at 6.5 s. 20 s leaves a wide margin and still catches a real hang.
            Duration stallThreshold { 20000 };
            Duration reportInterval { 5000 };
            std::function<void (Report)> logShortStall;
        };

        explicit Watchdog (std::function<bool (Report)> report);
        Watchdog (std::function<bool (Report)> report, Options options);
        void stop();
        bool failedToPersist() const noexcept { return writeFailed.load (std::memory_order_relaxed); }
        void pulse() noexcept { heartbeat.fetch_add (1, std::memory_order_relaxed); }

        /** The longest silence seen by the worker so far. Safe to read from any thread. */
        Duration peakSilence() const noexcept { return Duration (peak.load (std::memory_order_relaxed)); }

    private:
        std::atomic<std::uint64_t> heartbeat { 0 };
        std::atomic<std::int64_t> peak { 0 };
        std::atomic<bool> writeFailed { false };
        std::jthread worker;   // stops and joins before the atomics are destroyed
    };
}
