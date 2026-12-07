// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_MININGRATE_H
#define AGRARIAN_MININGRATE_H

#include <chrono>
#include <cstdint>

// Callers that share a meter between threads must serialize access.
// Measure actual attempts over elapsed wall time, not accepted shares.
class MiningRate
{
public:
    static int64_t Now()
    {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    void Record(uint32_t tested, int64_t now)
    {
        if (started < 0 || now - lastWork >= 5000) {
            *this = {};
            started = now;
        }
        total += tested;
        lastWork = now;
        if (now - started >= 2000) {
            rate = total * 1000 / (now - started);
            total = 0;
            started = now;
        }
    }

    uint64_t Recent(int64_t now) const
    {
        return lastWork >= 0 && now - lastWork < 5000 ? rate : 0;
    }

private:
    int64_t started{-1}, lastWork{-1};
    uint64_t total{0}, rate{0};
};

#endif
