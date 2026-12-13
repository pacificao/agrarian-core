// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_MININGRATE_H
#define AGRARIAN_MININGRATE_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>

// Callers that share a meter between threads must serialize access. Batches
// carry their monotonic start and finish times so concurrent work is attributed
// to wall-clock time rather than to the order in which threads report completion.
class MiningRate
{
public:
    static int64_t Now()
    {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    void Record(uint64_t tested, int64_t batchStarted, int64_t batchFinished)
    {
        if (!tested || batchFinished < batchStarted)
            return;

        // An unfinished long batch is not idleness. Expire only when new work
        // starts at least kIdleMs after the latest completed work.
        if (hasCompletion && batchStarted > lastCompletion &&
            Elapsed(batchStarted, lastCompletion) >= kIdleMs)
            *this = {};

        if (!hasWork) {
            firstWork = batchStarted;
            hasWork = true;
        } else {
            firstWork = std::min(firstWork, batchStarted);
        }

        AddBatch(tested, batchStarted, batchFinished,
            hasCompletion ? std::max(batchFinished, lastCompletion) : batchFinished);
        if (!hasCompletion || batchFinished > lastCompletion)
            lastCompletion = batchFinished;
        hasCompletion = true;
    }

    uint64_t Recent(int64_t now) const
    {
        if (!hasWork || !hasCompletion || now < lastCompletion ||
            Elapsed(now, lastCompletion) >= kIdleMs || now < firstWork ||
            Elapsed(now, firstWork) < kWindowMs)
            return 0;

        const long double windowStart = static_cast<long double>(now) - kWindowMs;
        long double hashes = 0;
        for (size_t slot = 0; slot < buckets.size(); ++slot) {
            if (!bucketValid[slot])
                continue;

            const long double bucketStart = static_cast<long double>(bucketIds[slot]) * kBucketMs;
            const long double bucketEnd = bucketStart + kBucketMs;
            const long double overlap = std::max(0.0L,
                std::min(static_cast<long double>(now), bucketEnd) -
                std::max(windowStart, bucketStart));
            if (overlap > 0)
                hashes += buckets[slot] * overlap / kBucketMs;
        }

        return CalculateRate(hashes, kWindowMs);
    }

private:
    static constexpr uint64_t kWindowMs = 2000;
    static constexpr uint64_t kIdleMs = 5000;
    static constexpr int64_t kBucketMs = 50;
    static constexpr int64_t kHistoryMs = 7000;
    static constexpr size_t kBucketCount = 144; // More than the 141 bins a 7s span can touch.

    static uint64_t Elapsed(int64_t later, int64_t earlier)
    {
        // Unsigned subtraction yields the exact non-negative distance even if
        // the monotonic clock's epoch is negative or spans zero.
        return static_cast<uint64_t>(later) - static_cast<uint64_t>(earlier);
    }

    static int64_t BucketId(int64_t timeMs)
    {
        int64_t result = timeMs / kBucketMs;
        if (timeMs % kBucketMs < 0)
            --result; // floor division for negative monotonic epochs/test fixtures.
        return result;
    }

    static size_t BucketSlot(int64_t bucketId)
    {
        const auto count = static_cast<int64_t>(kBucketCount);
        int64_t slot = bucketId % count;
        if (slot < 0)
            slot += count;
        return static_cast<size_t>(slot);
    }

    void AddToBucket(int64_t bucketId, long double hashes)
    {
        const size_t slot = BucketSlot(bucketId);
        if (!bucketValid[slot] || bucketIds[slot] != bucketId) {
            bucketIds[slot] = bucketId;
            buckets[slot] = 0;
            bucketValid[slot] = true;
        }
        buckets[slot] += hashes;
    }

    void AddBatch(uint64_t tested, int64_t batchStarted, int64_t batchFinished, int64_t referenceTime)
    {
        const uint64_t durationMs = Elapsed(batchFinished, batchStarted);
        // Mining batches are normally short. Distribute them across the one
        // or two touched buckets, avoiding extra work for normal batches while
        // limiting time-quantization error to the 50ms bucket size.
        if (durationMs <= kBucketMs) {
            if (referenceTime >= batchFinished &&
                Elapsed(referenceTime, batchFinished) <= kHistoryMs) {
                const int64_t firstBucket = BucketId(batchStarted);
                const int64_t lastBucket = BucketId(batchFinished);
                if (firstBucket == lastBucket || !durationMs) {
                    AddToBucket(durationMs ? firstBucket : BucketId(batchFinished),
                        static_cast<long double>(tested));
                } else {
                    const long double firstEnd = static_cast<long double>(firstBucket + 1) * kBucketMs;
                    const long double firstOverlap = firstEnd - batchStarted;
                    AddToBucket(firstBucket, static_cast<long double>(tested) * firstOverlap / durationMs);
                    AddToBucket(lastBucket, static_cast<long double>(tested) *
                        (durationMs - firstOverlap) / durationMs);
                }
            }
            return;
        }

        const long double start = batchStarted;
        const long double finish = batchFinished;
        const long double duration = finish - start;
        const long double retainedFloor = static_cast<long double>(referenceTime) - kHistoryMs;

        // Keep only the recent history needed by the 2s estimate and 5s stale
        // timeout. For long GPU/CPU batches, distribute work proportionally
        // over the retained portion of the measured interval.
        const long double retainedStart = std::max(start, retainedFloor);
        const long double retainedFinish = std::min(finish, static_cast<long double>(referenceTime));
        if (retainedStart >= retainedFinish)
            return;
        int64_t bucket = BucketId(static_cast<int64_t>(retainedStart));
        const int64_t lastBucket = BucketId(static_cast<int64_t>(retainedFinish));
        while (bucket <= lastBucket) {
            const long double bucketStart = static_cast<long double>(bucket) * kBucketMs;
            const long double bucketEnd = bucketStart + kBucketMs;
            const long double overlap = std::max(0.0L,
                std::min(retainedFinish, bucketEnd) - std::max(retainedStart, bucketStart));
            if (overlap > 0)
                AddToBucket(bucket, static_cast<long double>(tested) * overlap / duration);
            if (bucket == std::numeric_limits<int64_t>::max())
                break;
            ++bucket;
        }
    }

    static uint64_t CalculateRate(long double hashes, uint64_t elapsedMs)
    {
        if (!elapsedMs)
            return 0;
        const long double rate = hashes * 1000.0L / elapsedMs;
        // RPC callers expose the local rate as a signed JSON integer. Keep
        // the meter's upper bound representable by that unchanged schema.
        const auto maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        return rate >= static_cast<long double>(maximum) ? maximum : static_cast<uint64_t>(rate);
    }

    std::array<long double, kBucketCount> buckets{};
    std::array<int64_t, kBucketCount> bucketIds{};
    std::array<bool, kBucketCount> bucketValid{};
    int64_t firstWork{0}, lastCompletion{0};
    bool hasWork{false}, hasCompletion{false};
};

#endif
