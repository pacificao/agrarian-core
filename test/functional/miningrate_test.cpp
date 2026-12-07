// Distributed under the MIT software license, see COPYING.
#include "miningrate.h"
#include <cassert>

int main()
{
    MiningRate meter;
    assert(meter.Recent(0) == 0);
    meter.Record(1000, 0);
    meter.Record(1000, 1000);
    assert(meter.Recent(1000) == 0);
    meter.Record(1000, 2000);
    assert(meter.Recent(2000) == 1500);
    meter.Record(600, 3000);
    meter.Record(600, 4000);
    assert(meter.Recent(4000) == 600);
    assert(meter.Recent(8999) == 600);
    assert(meter.Recent(9000) == 0);
    meter.Record(10, 9500);
    assert(meter.Recent(9500) == 0);
    meter = {};
    assert(meter.Recent(9500) == 0);
}
