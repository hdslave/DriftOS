// base::rt::FaultTally (the audio thread's page faults, period by period, for audio_diagnostics).
#include "base/rt/FaultTally.h"

#include <catch_amalgamated.hpp>

using base::rt::FaultTally;

TEST_CASE("FaultTally: a start, then each period's faults from running counts", "[base][rt]")
{
    FaultTally t;
    CHECK_FALSE(t.started());
    const auto unavailable = t.sample(-1, -1);
    CHECK(unavailable.minor == 0);
    CHECK(unavailable.major == 0);
    CHECK_FALSE(t.started()); // an unavailable reading is not the start

    const auto first = t.sample(10, 2);
    CHECK(t.started());
    CHECK(first.minor == 0);
    CHECK(first.major == 0);
    CHECK(t.before().minor == 10);
    CHECK(t.before().major == 2);
    CHECK(t.periods() == 0);

    const auto a = t.sample(12, 2); // two minor
    CHECK(a.minor == 2);
    CHECK(a.major == 0);
    const auto b = t.sample(12, 3); // one major
    CHECK(b.minor == 0);
    CHECK(b.major == 1);
    const auto c = t.sample(20, 3); // eight minor
    CHECK(c.minor == 8);
    CHECK(c.major == 0);
    const auto d = t.sample(20, 3); // none
    CHECK(d.minor == 0);
    CHECK(d.major == 0);
    t.sample(-1, 5); // unavailable: no period
    const auto e = t.sample(15, 3); // a count that falls: no new faults, and the next period counts from 20
    CHECK(e.minor == 0);
    const auto f = t.sample(21, 3);
    CHECK(f.minor == 1);

    CHECK(t.periods() == 6);
    CHECK(t.total().minor == 11);
    CHECK(t.total().major == 1);
    CHECK(t.periodsWithMinor() == 3);
    CHECK(t.periodsWithMajor() == 1);
    CHECK(t.mostInOnePeriod().minor == 8);
    CHECK(t.mostInOnePeriod().major == 1);
    CHECK(t.before().minor == 10); // the start stays
}
