// The empty OPEN PROJECT frame, opened from HOME without a project source.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

TEST_CASE("snapshot.project_open: OPEN PROJECT matches the empty project table reference", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("project.open"));
    const auto d = fx.against("project_open");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
