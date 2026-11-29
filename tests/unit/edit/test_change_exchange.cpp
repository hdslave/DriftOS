// edit::ChangeSet's track exchange records: kept in order and with their repeats by merge() and normalise() (two
// exchanges compose in order, the same one twice is none), counted by empty() / size(), dropped by clear().
#include "edit/ChangeSet.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
edit::TrackExchange x(int s, int a, int b)
{
    return {base::SceneIndex {s}, base::TrackIndex {a}, base::TrackIndex {b}};
}
} // namespace

TEST_CASE("edit.changes: track exchanges keep their order and repeats", "[edit][track-exchange]")
{
    edit::ChangeSet c;
    CHECK(c.empty());
    c.add(x(1, 2, 3));
    CHECK_FALSE(c.empty());
    CHECK(c.size() == 1);
    edit::ChangeSet d;
    d.add(x(1, 3, 4));
    d.add(x(1, 2, 3));
    c.merge(d);
    c.normalise();
    const std::vector<edit::TrackExchange> want {x(1, 2, 3), x(1, 3, 4), x(1, 2, 3)};
    CHECK(std::vector<edit::TrackExchange>(c.exchanges().begin(), c.exchanges().end()) == want);
    c.clear();
    CHECK(c.empty());
    CHECK(c.exchanges().empty());
}
