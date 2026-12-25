// app::ChangeGate: due when a counter moved, when the work is to be done again, and every so often regardless.
#include "app/ChangeGate.h"

#include <catch_amalgamated.hpp>

using Gate = app::ChangeGate<2>;

TEST_CASE("change gate: due once per change", "[app][changegate]")
{
    Gate gate;
    CHECK(gate.due({1, 1})); // nothing known yet
    CHECK_FALSE(gate.due({1, 1}));
    CHECK(gate.due({1, 2}));
    CHECK_FALSE(gate.due({1, 2}));
    CHECK(gate.due({0, 2})); // back as well as forth
    CHECK_FALSE(gate.due({0, 2}));
}

TEST_CASE("change gate: unfinished work is due again at once", "[app][changegate]")
{
    Gate gate;
    REQUIRE(gate.due({1, 1}));
    gate.again();
    CHECK(gate.due({1, 1}));
    CHECK_FALSE(gate.due({1, 1}));
}

TEST_CASE("change gate: a change no counter tells of waits for the recheck", "[app][changegate]")
{
    Gate gate;
    REQUIRE(gate.due({1, 1}));
    int due = 0;
    for (int call = 1; call <= 4 * Gate::kRecheck; ++call)
        due += gate.due({1, 1}) ? 1 : 0;
    CHECK(due == 4);
}
