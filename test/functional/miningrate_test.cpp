// Distributed under the MIT software license, see COPYING.
#include "miningrate.h"

#include <atomic>
#include <cassert>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

int main()
{
    // Startup: the first batch is 1,000 hashes performed over [-1s, 0], not
    // 1,000 hashes instantaneously at the start of the measurement interval.
    MiningRate startup;
    assert(startup.Recent(0) == 0);
    startup.Record(1000, -1000, 0);
    startup.Record(1000, 0, 1000);
    assert(startup.Recent(1000) == 1000);
    assert(startup.Recent(2000) == 500); // One second of work, one second idle.

    // Exact legacy example: completion-only accounting reports 1,500 H/s for
    // these timestamps. Explicit batch intervals correctly report 1,000 H/s.
    MiningRate sequential;
    sequential.Record(1000, -1000, 0);
    sequential.Record(1000, 0, 1000);
    sequential.Record(1000, 1000, 2000);
    assert(sequential.Recent(2000) == 1000);

    // Short production-sized CPU/GPU batches are distributed over their
    // measured wall-time interval, including batches crossing bucket edges.
    MiningRate shortBatches;
    for (int64_t start = 0; start < 2000; start += 100)
        shortBatches.Record(100, start, start + 100);
    assert(shortBatches.Recent(2000) == 1000);

    // Changing throughput is reflected by a rolling wall-clock sample.
    MiningRate variable;
    variable.Record(2000, 0, 1000);
    variable.Record(2000, 1000, 2000);
    assert(variable.Recent(2000) == 2000);
    variable.Record(1000, 2000, 3000);
    variable.Record(1000, 3000, 4000);
    assert(variable.Recent(4000) == 1000);

    // Large GPU batches and different scan durations use attempts divided by
    // actual wall time, not batch count or accepted-share count.
    MiningRate gpu;
    gpu.Record(2'000'000, 0, 1000);
    gpu.Record(2'000'000, 1000, 2000);
    assert(gpu.Recent(2000) == 2'000'000);
    gpu.Record(500'000, 2000, 3000);
    gpu.Record(500'000, 3000, 4000);
    assert(gpu.Recent(4000) == 500'000);

    // Multiple simultaneous CPU producers: all work over the same wall-time
    // interval is additive. Completion order cannot create a startup spike.
    MiningRate concurrent;
    concurrent.Record(1000, 0, 1000);
    concurrent.Record(1000, 0, 1000);
    concurrent.Record(1000, 1000, 2000);
    concurrent.Record(1000, 1000, 2000);
    assert(concurrent.Recent(2000) == 2000);

    // A delayed/out-of-order completion still contributes over its own interval.
    MiningRate reordered;
    reordered.Record(1000, 1000, 2000);
    reordered.Record(1000, 0, 1000);
    assert(reordered.Recent(2000) == 1000);

    // A single long batch (including a GPU/kernel stall) is distributed over
    // its measured interval; the recent window reports its sustained rate.
    MiningRate longBatch;
    longBatch.Record(6000, 0, 3000);
    assert(longBatch.Recent(3000) == 2000);

    // Thermal throttling lowers effective throughput; a full pause clears the
    // meter, and resumed work must establish a fresh two-second window.
    MiningRate thermal;
    thermal.Record(4000, 0, 2000);
    assert(thermal.Recent(2000) == 2000);
    thermal.Record(1000, 2000, 4000);
    assert(thermal.Recent(4000) == 500);
    thermal = {};
    assert(thermal.Recent(4000) == 0);
    thermal.Record(1000, 5000, 6000);
    assert(thermal.Recent(6000) == 0);
    thermal.Record(1000, 6000, 7000);
    assert(thermal.Recent(7000) == 1000);

    // Five-second idle expiry, including exact boundary behavior. A new batch
    // after the idle interval must not inherit the old rate or measurement bins.
    MiningRate idle;
    idle.Record(1000, 0, 1000);
    idle.Record(1000, 1000, 2000);
    assert(idle.Recent(2000) == 1000);
    assert(idle.Recent(6999) == 0);
    idle.Record(1000, 6999, 7999); // 4,999ms gap: retain the same activity epoch.
    assert(idle.Recent(7999) >= 499 && idle.Recent(7999) <= 500);
    idle.Record(1000, 12999, 13999); // Exact 5,000ms boundary expires old data.
    assert(idle.Recent(13999) == 0);
    idle.Record(1000, 13999, 14999);
    assert(idle.Recent(14999) >= 999 && idle.Recent(14999) <= 1000);

    // Zero-work and invalid-time submissions cannot refresh the display or
    // alter the accumulator. Stop/restart and reconnect are represented by
    // resetting the per-session meter, as the worker does.
    MiningRate empty;
    empty.Record(0, 0, 10000);
    empty.Record(1000, 100, 50);
    assert(empty.Recent(10000) == 0);
    empty.Record(1000, 0, 1000);
    empty.Record(1000, 1000, 2000);
    assert(empty.Recent(2000) == 1000);
    empty = {};
    assert(empty.Recent(2000) == 0);

    // A 60-second simulated run is checked against independently counted work.
    MiningRate sustained;
    sustained.Record(30'000, 0, 30'000);
    sustained.Record(30'000, 30'000, 60'000);
    assert(sustained.Recent(60'000) == 1000);

    // Arithmetic limit: accumulation and scaling saturate instead of wrapping.
    MiningRate limits;
    limits.Record(std::numeric_limits<uint64_t>::max(), 0, 2000);
    const auto halfMax = std::numeric_limits<uint64_t>::max() / 2;
    // MSVC treats long double as double, so allow its wider final rounding
    // while still detecting wraparound or saturation in the wrong direction.
    constexpr uint64_t roundingTolerance = 1'000'000;
    assert(limits.Recent(2000) >= halfMax - roundingTolerance &&
           limits.Recent(2000) <= halfMax + roundingTolerance);
    limits.Record(1, std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max());
    MiningRate rpcLimit;
    rpcLimit.Record(std::numeric_limits<uint64_t>::max(), 0, 1);
    rpcLimit.Record(std::numeric_limits<uint64_t>::max(), 2000, 2001);
    assert(rpcLimit.Recent(2001) == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()));

    // Concurrent producer and query stress with caller-managed synchronization.
    MiningRate shared;
    std::mutex lock;
    std::atomic<bool> failed{false};
    std::vector<std::thread> producers;
    for (unsigned thread = 0; thread < 8; ++thread) {
        producers.emplace_back([&] {
            for (unsigned n = 0; n < 1000; ++n) {
                std::lock_guard<std::mutex> guard(lock);
                shared.Record(1, 0, 2000);
                const auto rate = shared.Recent(2000);
                if (rate > 4000)
                    failed = true;
            }
        });
    }
    for (auto& producer : producers)
        producer.join();
    assert(!failed);
    {
        std::lock_guard<std::mutex> guard(lock);
        assert(shared.Recent(2000) >= 3999 && shared.Recent(2000) <= 4000);
    }
}
