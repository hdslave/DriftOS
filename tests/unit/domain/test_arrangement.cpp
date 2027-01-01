// domain::arrangement: the ARRANGER's row edits over the CommandBus — insert / append / edit / move / duplicate /
// delete / clear / paste, each one undo step restored exactly, knob turns of one field coalescing, refusals as null.
#include "domain/Arrangement.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <random>
#include <vector>

using namespace domain::arrangement;

namespace
{
const std::vector<model::Section>& rows(const edit::CommandBus& bus) { return bus.project().arrangement.sections; }
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}
} // namespace

TEST_CASE("arrangement: insert, append, edit, undo / redo")
{
    edit::CommandBus bus;
    double clock = 0;
    bus.setClock([&] { return clock; });
    REQUIRE(run(bus, appendRow(bus.project(), rowOf(2, 3))));
    REQUIRE(run(bus, insertRow(bus.project(), 0, rowOf(1, 0))));
    REQUIRE(rows(bus).size() == 2);
    CHECK(rows(bus)[0].scene == 1);
    CHECK(rows(bus)[1].scene == 2);
    CHECK(rows(bus)[1].pattern == 3);
    CHECK(rows(bus)[1].repeats == 1);
    CHECK_FALSE(rows(bus)[1].bpm);
    CHECK_FALSE(insertRow(bus.project(), 3, rowOf(0, 0))); // past END OF ARRANGEMENT
    CHECK(insertRow(bus.project(), 2, rowOf(0, 0)));       // END itself = append

    clock = 5000;
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Repeat, 4)));
    clock += 100;
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Repeat, 5))); // coalesces with the turn before
    CHECK(rows(bus)[1].repeats == 5);
    CHECK_FALSE(editField(bus.project(), 1, RowField::Repeat, 5)); // no change
    CHECK(length16(bus.project(), rows(bus)[1]) == 5 * 16);
    REQUIRE(bus.undo()); // both turns at once
    CHECK(rows(bus)[1].repeats == 1);
    REQUIRE(bus.redo());
    CHECK(rows(bus)[1].repeats == 5);

    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Bpm, 133.37)));
    CHECK(rows(bus)[1].bpm == 133.4); // 0.1 steps
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Bpm, 0)));
    CHECK_FALSE(rows(bus)[1].bpm); // below 20 = "--"
    CHECK(rowValue(bus.project(), 1, RowField::Bpm) == 0);
    CHECK(withField(rowOf(0, 0), RowField::Repeat, 500).repeats == kMaxRepeats);
    CHECK(rowValue(bus.project(), 9, RowField::Repeat) == 1); // END OF ARRANGEMENT: the default
}

TEST_CASE("arrangement: move, duplicate, delete, clear, clipboard")
{
    edit::CommandBus bus;
    for (int s = 0; s < 4; ++s)
        REQUIRE(run(bus, appendRow(bus.project(), rowOf(s, 0))));
    const auto before = bus.project().arrangement;

    REQUIRE(run(bus, moveRow(bus.project(), 0, 2)));
    CHECK(rows(bus)[0].scene == 1);
    CHECK(rows(bus)[2].scene == 0);
    CHECK_FALSE(moveRow(bus.project(), 1, 1));
    CHECK_FALSE(moveRow(bus.project(), 0, 4));
    REQUIRE(bus.undo());
    CHECK(bus.project().arrangement == before);

    REQUIRE(run(bus, duplicateRow(bus.project(), 1)));
    REQUIRE(rows(bus).size() == 5);
    CHECK(rows(bus)[2].scene == 1);
    REQUIRE(run(bus, deleteRow(bus.project(), 0)));
    CHECK(rows(bus)[0].scene == 1);
    CHECK_FALSE(deleteRow(bus.project(), 4));
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().arrangement == before);

    RowClipboard clip;
    CHECK_FALSE(clip.copy(bus.project(), 4)); // END OF ARRANGEMENT
    CHECK_FALSE(clip.pasteBefore(bus.project(), 0));
    REQUIRE(clip.copy(bus.project(), 3));
    REQUIRE(run(bus, clip.pasteBefore(bus.project(), 0)));
    CHECK(rows(bus)[0].scene == 3);
    CHECK(rows(bus).size() == 5);

    REQUIRE(run(bus, clear(bus.project())));
    CHECK(rows(bus).empty());
    CHECK_FALSE(clear(bus.project()));
    REQUIRE(bus.undo());
    CHECK(rows(bus).size() == 5);
    CHECK(clip.hasRow()); // the clipboard is not part of the document
}

TEST_CASE("arrangement: overwrite uses the copied snapshot, retains destination extensions and never shifts rows")
{
    edit::CommandBus bus;
    auto p = model::newProject();
    p->arrangement.sections = {{2, 3, 7, {}, {}}, {4, 5, 1, 110.0, {}}, {9, 10, 11, {}, {}}};
    p->arrangement.sections[1].unknown.fields.push_back({99, {std::byte {1}}});
    bus.replaceProject(std::move(p));
    RowClipboard clip;
    CHECK_FALSE(clip.pasteOver(bus.project(), 0));
    REQUIRE(clip.copy(bus.project(), 0));
    CHECK_FALSE(clip.pasteOver(bus.project(), -1));
    CHECK_FALSE(clip.pasteOver(bus.project(), 3));
    CHECK_FALSE(clip.pasteOver(bus.project(), 0));
    auto expected = rows(bus)[0];
    expected.unknown = rows(bus)[1].unknown;
    REQUIRE(run(bus, deleteRow(bus.project(), 0)));
    const auto original = rows(bus);
    bus.setApplyHook([](const edit::ChangeSet& c, const model::Project&) {
        CHECK(c.touches(edit::Structure::Arrangement));
        CHECK(c.rowEdits().empty());
    });
    REQUIRE(run(bus, clip.pasteOver(bus.project(), 0)));
    REQUIRE(rows(bus).size() == 2);
    CHECK(rows(bus)[0] == expected);
    CHECK(rows(bus)[1] == original[1]);
    REQUIRE(bus.undo());
    CHECK(rows(bus) == original);
    REQUIRE(bus.redo());
    CHECK(rows(bus)[0] == expected);
}

TEST_CASE("arrangement: the row limit")
{
    edit::CommandBus bus;
    auto p = model::newProject();
    p->arrangement.sections.resize(static_cast<std::size_t>(kMaxRows));
    bus.replaceProject(std::move(p));
    CHECK_FALSE(appendRow(bus.project(), rowOf(0, 0)));
    CHECK_FALSE(insertRow(bus.project(), 0, rowOf(0, 0)));
    CHECK_FALSE(duplicateRow(bus.project(), 0));
    CHECK(deleteRow(bus.project(), 0));
}

TEST_CASE("arrangement: every edit reports how the rows moved, UNDO brings a deleted row back as itself")
{
    edit::CommandBus bus;
    std::vector<int> ids;                  // a list that only hears of the edits
    std::map<int, model::Section> content; // what the row with this id was inserted with
    std::map<std::uint32_t, int> gone;     // by the deletion's number
    int next = 0, back = 0;
    bool history = false; // UNDO or REDO runs: a row it inserts was there before
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) {
        CHECK(c.touches(edit::Structure::Arrangement));
        for (const auto& e : c.rowEdits())
        {
            CHECK((! history || e.from >= 0 || e.deletion != 0));
            int id = e.from < 0 && e.deletion == 0 ? next++ : -1;
            if (e.from >= 0)
            {
                id = ids[static_cast<std::size_t>(e.from)];
                ids.erase(ids.begin() + e.from);
            }
            else if (e.deletion != 0)
            {
                REQUIRE(gone.contains(e.deletion));
                id = gone[e.deletion];
                ++back;
            }
            if (e.to >= 0)
                ids.insert(ids.begin() + e.to, id);
            else
                CHECK(gone.emplace(e.deletion, id).second); // a number of its own
        }
        const auto& now = p.arrangement.sections;
        REQUIRE(now.size() == ids.size());
        for (std::size_t i = 0; i < now.size(); ++i)
        {
            const auto [known, isNew] = content.emplace(ids[i], now[i]);
            CHECK((isNew || known->second == now[i]));
        }
    });
    std::mt19937 rng(7);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    RowClipboard clip;
    for (int i = 0; i < 600; ++i)
    {
        CAPTURE(i);
        const auto& p = bus.project();
        const int n = rowCount(p);
        if (i % 50 == 20) // a recording pass: the edits made in it are undone as one
            bus.beginGroup("RECORD");
        if (i % 50 == 25)
            bus.endGroup();
        auto row = rowOf(pick(16), pick(16));
        row.repeats = 1 + pick(99);
        const int kind = n == 0 ? 0 : pick(9);
        history = kind >= 6;
        switch (kind)
        {
        case 0: run(bus, insertRow(p, pick(n + 1), row)); break;
        case 1: run(bus, appendRow(p, row)); break;
        case 2: run(bus, duplicateRow(p, pick(n))); break;
        case 3: run(bus, moveRow(p, pick(n), pick(n))); break;
        case 4: run(bus, deleteRow(p, pick(n))); break;
        case 5:
            clip.copy(p, pick(n));
            run(bus, clip.pasteBefore(p, pick(n + 1)));
            break;
        case 6:
        case 7: bus.undo(); break;
        default: bus.redo(); break;
        }
    }
    CHECK(back > 20);
}
