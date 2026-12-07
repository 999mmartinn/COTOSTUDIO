#include "Watchdog.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace recovery
{
Watchdog::Monitor::Monitor (Clock::time_point started, Duration limit, Duration interval, Duration gap)
    : previous (started), threshold (limit), reportInterval (interval), maxSampleGap (gap)
{
}

std::optional<Watchdog::Report> Watchdog::Monitor::sample (Clock::time_point now, std::uint64_t heartbeat)
{
    const auto gap = std::chrono::duration_cast<Duration> (now - previous);
    previous = now;
    const bool continuous = gap <= maxSampleGap;

    if (heartbeat != lastHeartbeat)
    {
        lastHeartbeat = heartbeat;
        peak = std::max (peak, silence + (continuous ? gap : Duration {}));
        std::optional<Report> result;
        if (reported)
            result = Report { silence + (continuous ? gap : Duration {}), true, false };

        silence = lastReport = Duration {};
        reported = false;
        return result;
    }

    // If the watchdog also stopped getting CPU, it cannot establish a UI stall
    // for that period (for example during suspend or intensive scheduling).
    if (! continuous)
    {
        if (! reported)
            silence = Duration {};

        return {};
    }

    silence += gap;
    peak = std::max (peak, silence);
    if (silence < threshold || (reported && silence - lastReport < reportInterval))
        return {};

    const bool first = ! reported;
    reported = true;
    lastReport = silence;
    return Report { silence, false, first };
}

Watchdog::Watchdog (std::function<bool (Report)> report)
    : Watchdog (std::move (report), Options {})
{
}

Watchdog::Watchdog (std::function<bool (Report)> report, Options options)
    : worker ([this, report = std::move (report), options] (std::stop_token stop)
      {
          std::mutex mutex;
          std::condition_variable_any wait;
          std::unique_lock lock (mutex);
          Monitor monitor (Clock::now(), options.stallThreshold, options.reportInterval, 3 * options.sampleInterval);
          std::optional<Monitor> timeline;
          if (options.logShortStall)
              timeline.emplace (Clock::now(), Duration { 1000 }, options.reportInterval, 3 * options.sampleInterval);

          while (! stop.stop_requested())
          {
              wait.wait_for (lock, stop, options.sampleInterval, [] { return false; });
              if (stop.stop_requested())
                  break;

              const auto now = Clock::now();
              const auto counter = heartbeat.load (std::memory_order_relaxed);
              const auto event = monitor.sample (now, counter);
              peak.store (monitor.peakSilence().count(), std::memory_order_relaxed);

              if (event)
              {
                  try
                  {
                      if (! report (*event))
                          writeFailed.store (true, std::memory_order_relaxed);
                  }
                  catch (...)
                  {
                      // Diagnostic storage must not terminate the host.
                      writeFailed.store (true, std::memory_order_relaxed);
                  }
              }

              if (timeline.has_value())
                  if (const auto sample = timeline->sample (now, counter); sample && (sample->first || sample->recovered))
                      try { options.logShortStall (*sample); }
                      catch (...) {} // An optional measurement cannot stop the watchdog.
          }
      })
{
}

void Watchdog::stop()
{
    worker.request_stop();
    if (worker.joinable())
        worker.join();
}
}
