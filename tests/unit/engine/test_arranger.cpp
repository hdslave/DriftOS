// Song mode on the audio thread (ARR-004…008; ported from v1 test_arr_sequencer): the Arranger against the scene switcher's boundary contract on
// a transport model — row changes on the exact pattern-end frames (mixed lengths 8/16/64, repeats, fixed and "--"
// BPMs, every PATTERN QUANTIZE unit), end stop and loop, manual switches refused, SPP = the start table at every row
// start, startFrom / locate, plan swaps while playing, a list edited while it plays, 999 rows.
#include "ArrTestUtil.h"

#include "engine/seq/ArrangementPlan.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace arrtest;

namespace
{
// The acceptance song: five rows, pattern lengths 16 / 8 / 64 / 16 / 8, repeats, fixed and "--" BPMs.
const std::vector<Row> kSong {
    {0, 0, 16, 2, 0.0f},   // 1.1 ×2  --   (120 BPM in force)
    {0, 1, 8, 3, 140.0f},  // 1.2 ×3  140
    {1, 0, 64, 1, 0.0f},   // 2.1 ×1  --   (stays 140)
    {0, 2, 16, 1, 90.0f},  // 1.3 ×1  90
    {1, 1, 8, 2, 0.0f},    // 2.2 ×2  --   (stays 90)
};

std::vector<std::pair<std::int64_t, int>> rowSwitches(const SongRig& rig, const std::vector<Row>& rows)
{
    // The switches the rig saw, as (frame, row) — rows differ from their predecessor, so every row change switches.
    std::vector<std::pair<std::int64_t, int>> out;
    std::size_t row = 1;
    for (const auto& s : rig.switches)
    {
        if (row >= rows.size())
            break;
        if (s.scene == rows[row].scene && s.pattern == rows[row].pattern)
            out.emplace_back(s.frame, static_cast<int>(row++));
    }
    return out;
}

void playFromTop(SongRig& rig)
{
    rig.run(4); // stopped: the first row is cued (its scene / pattern and BPM)
    rig.origin = rig.clock.block * engine::kBlockFrames;
    rig.clock.command({engine::TransportCmd::Play, 0.0});
}

// A song of 8-step rows at 120 BPM, named by their patterns (A = 1.1 …; N, a new one), edited as the ARRANGER does it:
// every edit is installed with the RowEdit it reports (domain/Arrangement.h).
struct EditedSong
{
    static constexpr std::int64_t kPass = 44100;
    SongRig rig;
    std::vector<Row> rows;
    std::uint32_t deletions = 0;
    std::vector<std::pair<model::RowEdit, Row>> undos;

    static Row row(char name, int repeats) { return {0, name - 'A', 8, repeats, 0.0f}; }
    explicit EditedSong(std::vector<Row> song) : rows(std::move(song)) { setSong(rig, rows); }

    void install(std::vector<model::RowEdit> edits)
    {
        setSong(rig, rows);
        rig.plan->edits = std::move(edits);
        rig.seq.install(rig.plan.get());
    }
    model::RowEdit apply(model::RowEdit e, Row r = {}) // `r`: the row to insert
    {
        if (e.from >= 0)
        {
            r = rows[static_cast<std::size_t>(e.from)];
            rows.erase(rows.begin() + e.from);
        }
        if (e.to >= 0)
            rows.insert(rows.begin() + e.to, r);
        else
            e.deletion = ++deletions;
        undos.push_back({{e.to, e.from, e.deletion}, r});
        return e;
    }
    model::RowEdit insertRow(int at, Row r) { return apply({-1, at}, r); }
    model::RowEdit deleteRow(int at) { return apply({at, -1}); }
    model::RowEdit moveRow(int from, int to) { return apply({from, to}); }
    void undo()
    {
        const auto [edit, r] = undos.back();
        undos.pop_back();
        install({apply(edit, r)});
        undos.pop_back();
    }
    void replaceTwice() // the rows of other projects: two of them, then all of these
    {
        const auto all = rows;
        rows.resize(2);
        install({});
        rows = all;
        install({});
    }
    // Plays up to the middle of pass `n` (from 1) after PLAY; heard: the row of every pass so far.
    void playTo(int n)
    {
        while (static_cast<int>(heard.size()) < n && rig.clock.stops() == 0)
        {
            const auto middle = static_cast<std::int64_t>(heard.size()) * kPass + kPass / 2;
            rig.run((rig.origin + middle) / engine::kBlockFrames - rig.clock.block);
            if (rig.clock.playing)
                heard += static_cast<char>('A' + rig.sw.state().pattern);
        }
    }
    std::string heard;
    std::string shown() const // the playing row (from 1) and its pass, as the screen shows them
    {
        const auto s = rig.seq.playing();
        return s.row < 0 ? (s.remaining > 0 ? "deleted" : "none")
                         : std::to_string(s.row + 1) + ": " + std::to_string(s.repeats - s.remaining + 1) + " / "
                               + std::to_string(s.repeats);
    }
};
} // namespace

TEST_CASE("seq.arranger: a 5-row song changes rows on the exact pattern-end frames for every quantize unit",
          "[arrangement]")
{
    const auto unit = GENERATE(es::SwitchUnit::Pattern, es::SwitchUnit::Bar, es::SwitchUnit::Beat, es::SwitchUnit::Step,
                               es::SwitchUnit::Off);
    SongRig rig;
    rig.sw.setUnit(unit);
    setSong(rig, kSong);
    playFromTop(rig);
    const auto want = expectRows(kSong, 120.0);
    REQUIRE(want.rows.size() == 4);
    rig.run(want.endFrame / 64 + 40);
    // The model: 8 quarters at 120 BPM → frame 176 400; the rest follow from the block tempo steps.
    CHECK(want.rows.front().first == 176400);
    CHECK(rowSwitches(rig, kSong) == want.rows);
    // No switch other than the four row changes and, after the stop, the cue back to row 1 (immediate, block start).
    REQUIRE(rig.switches.size() == 5);
    const std::int64_t stopBlock = want.endFrame / 64 + 1; // the transport stops at the block after the end
    CHECK(rig.switches.back() == Switch {stopBlock * 64, 0, 0});
    CHECK(rig.clock.stops() == 1);
    CHECK_FALSE(rig.seq.active());
    CHECK(rig.seq.playing().row == -1);
    // Fixed BPMs step at the row change (the next block start); "--" keeps the tempo in force.
    std::vector<double> tempos;
    for (const auto& c : rig.clock.commands)
        if (c.kind == engine::TransportCmd::SetTempo && (tempos.empty() || tempos.back() != c.value))
            tempos.push_back(c.value);
    CHECK(tempos == std::vector<double> {140.0, 90.0});
    CHECK(rig.clock.tempo == 90.0);
}

TEST_CASE("seq.arranger: SPP out equals the start table at every row start and advances by sixteenths", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    std::int64_t last = -1;
    bool monotonic = true;
    for (int i = 0; i < 20000 && rig.clock.stops() == 0; ++i)
    {
        rig.step();
        if (rig.seq.active())
        {
            const auto pos = rig.seq.songPosition16th();
            monotonic = monotonic && pos >= last && pos - last <= 1;
            last = pos;
        }
    }
    CHECK(monotonic);
    CHECK(last == rig.plan->startPpq16[5] - 1); // the last sixteenth before the end
    REQUIRE(rig.rowStarts.size() == 5);
    for (const auto& [row, pos] : rig.rowStarts)
        CHECK(pos == rig.plan->startPpq16[static_cast<std::size_t>(row)]);
}

TEST_CASE("seq.arranger: loop plays row 1 again exactly at the end; repeats count passes", "[arrangement]")
{
    SongRig rig;
    rig.seq.setLoop(true);
    const std::vector<Row> rows {{0, 0, 8, 3, 0.0f}, {0, 5, 16, 1, 0.0f}};
    setSong(rig, rows);
    playFromTop(rig);
    rig.run(3000); // > 2 loops (10 quarters each at 120 BPM = 220 500 frames ≈ 3 445 blocks per loop… run 3000 + more)
    rig.run(4000);
    // Row 2 at 3 × 2 quarters = 6 q (132 300 frames), row 1 again at 10 q (220 500), row 2 at 16 q (352 800), …
    REQUIRE(rig.switches.size() >= 3);
    CHECK(rig.switches[0] == Switch {132300, 0, 5});
    CHECK(rig.switches[1] == Switch {220500, 0, 0});
    CHECK(rig.switches[2] == Switch {352800, 0, 5});
    CHECK(rig.clock.stops() == 0);
    CHECK(rig.seq.active());
}

TEST_CASE("seq.arranger: PATTERN SWITCH CONTINUE leaves every row change of a song where RESTART has it", "[arrangement]")
{
    const auto play = [](bool continues) {
        SongRig rig;
        rig.sw.setContinue(continues);
        setSong(rig, kSong);
        playFromTop(rig);
        for (int i = 0; i < 20000 && rig.clock.stops() == 0; ++i)
            rig.step();
        return std::pair {rig.switches, rig.rowStarts};
    };
    const auto restart = play(false);
    REQUIRE(restart.first.size() >= 4);
    CHECK(play(true) == restart);
}

TEST_CASE("seq.arranger: manual scene/pattern requests are refused while song mode is on", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f)); // the plan is not installed yet (step 5 installs it)
    rig.step();
    CHECK(rig.seq.refusesSwitch(17.0f));
    CHECK_FALSE(rig.seq.refusesSwitch(-1.0f)); // cancel, block, unblock still pass
    CHECK_FALSE(rig.seq.refusesSwitch(-2.0f));
    CHECK(rig.seq.suspendsChain());
    rig.seq.setSongMode(false);
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f));
    CHECK_FALSE(rig.seq.suspendsChain());
    rig.seq.setSongMode(true);
    auto empty = std::make_unique<es::ArrangementPlan>(); // an empty arrangement: song mode does nothing
    rig.installed = empty.get();
    rig.step();
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f));
}

TEST_CASE("seq.arranger: startFrom cues a row when stopped and jumps at the row end when playing",
          "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    rig.run(2);
    rig.seq.startFrom(2, false); // row 3 (2.1, 64 steps)
    rig.run(2);
    CHECK(rig.sw.state().scene == 1);
    CHECK(rig.sw.state().pattern == 0);
    CHECK(rig.seq.songPosition16th() == rig.plan->startPpq16[2]);
    const std::int64_t playAt = rig.clock.block * 64;
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.step();
    CHECK(rig.seq.playing().row == 2);
    CHECK(rig.seq.playing().remaining == 1);
    // While playing: jump to row 1 at the end of the current pass (16 quarters at 120 BPM = 352 800 frames).
    rig.seq.startFrom(0, true);
    rig.run(6000);
    REQUIRE_FALSE(rig.switches.empty());
    const auto it =
        std::find_if(rig.switches.begin(), rig.switches.end(), [&](const Switch& s) { return s.frame > playAt; });
    REQUIRE(it != rig.switches.end());
    CHECK(*it == Switch {playAt + 352800, 0, 0});
    // The cue returns to row 1 after a stop at the top.
    rig.clock.command({engine::TransportCmd::Stop, 1.0});
    rig.run(3);
    CHECK(rig.seq.playing().cued == 0);
}

TEST_CASE("seq.arranger: pause holds the row and pass; locate16th cues the row and pass that contain it",
          "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.run(3000); // inside row 2 (starts at 176 400 frames = block 2 756)
    REQUIRE(rig.seq.playing().row == 1);
    const auto rowBefore = rig.seq.playing();
    rig.clock.command({engine::TransportCmd::Stop, 0.0}); // pause
    rig.run(10);
    CHECK(rig.seq.playing().row == rowBefore.row);
    CHECK(rig.seq.playing().remaining == rowBefore.remaining);
    // SPP while stopped (to the top): sixteenth 45 lies in row 2 (starts at 32, 8 per pass), its 2nd pass → cued at
    // that pass's start (40), 2 passes left. Row 3 (64 steps) starts at 56.
    rig.clock.command({engine::TransportCmd::Stop, 1.0});
    rig.run(2);
    rig.seq.locate16th(45);
    rig.run(2);
    CHECK(rig.seq.playing().cued == 1);
    CHECK(rig.seq.songPosition16th() == 40);
    CHECK(rig.sw.state().pattern == 1);
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.step();
    CHECK(rig.seq.playing().row == 1);
    CHECK(rig.seq.playing().remaining == 2);
    rig.seq.locate16th(57); // playing: row 3 at the next pattern end
    rig.run(1500);          // 8 steps at 140 BPM = 37 800 frames
    CHECK(rig.seq.playing().row == 2);
}

TEST_CASE("seq.arranger: a new plan keeps the playing row; song mode off leaves the pattern playing", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.run(3000);
    REQUIRE(rig.seq.playing().row == 1);
    auto shorter = std::make_unique<es::ArrangementPlan>(*rig.plan);
    shorter->count = 2;
    shorter->startPpq16[2] = rig.plan->startPpq16[2];
    rig.installed = shorter.get();
    rig.run(1);
    CHECK(rig.seq.playing().row == 1);
    rig.run(4000); // row 2 ends at 14 quarters (≈ 2.57 s at 140 after 4 s): the shorter song ends there
    CHECK(rig.clock.stops() == 1);
    // Song mode off while playing: the current pattern keeps looping, no switch.
    SongRig r2;
    setSong(r2, kSong);
    playFromTop(r2);
    r2.run(1000);
    r2.seq.setSongMode(false);
    const auto n = r2.switches.size();
    r2.run(8000);
    CHECK(r2.switches.size() == n);
    CHECK(r2.clock.stops() == 0);
}

TEST_CASE("seq.arranger: REPEAT turned on the playing row keeps the passes played", "[arrangement]")
{
    // While pass `pass` of a row with `from` repeats plays, REPEAT is turned (one plan a value).
    struct Turn
    {
        int from, pass;
        std::vector<int> to;
        int shown, passes; // the pass shown then, and how often the row plays in all
    };
    const auto turn = GENERATE(values<Turn>({
        {2, 1, {3, 4}, 1, 4},
        {4, 3, {3}, 3, 3},        // to the pass that plays: it is the last one
        {4, 3, {3, 2, 1}, 1, 3},  // below it: the row ends at the next pattern end
        {4, 2, {3, 2, 1, 2, 3}, 2, 3}, // down past it and up again in one pass
        {2, 2, {3}, 2, 3},
    }));
    const int to = turn.to.back();
    CAPTURE(turn.from, turn.pass, to);
    SongRig rig;
    std::vector<Row> rows {{0, 0, 8, turn.from, 0.0f}, {0, 1, 8, 1, 0.0f}};
    setSong(rig, rows);
    playFromTop(rig);
    constexpr std::int64_t kPass = 44100; // 8 steps at 120 BPM
    rig.run(((turn.pass - 1) * kPass + kPass / 2) / engine::kBlockFrames);
    REQUIRE(rig.seq.playing().row == 0);
    REQUIRE(rig.seq.playing().remaining == turn.from - turn.pass + 1);
    for (const int repeats : turn.to)
    {
        rows[0].repeats = repeats;
        setSong(rig, rows);
        rig.seq.install(rig.plan.get());
    }
    CHECK(rig.seq.playing().repeats == to);
    CHECK(rig.seq.playing().remaining == to - turn.shown + 1);
    CHECK(rig.seq.songPosition16th() / 8 == turn.shown - 1);
    rig.run(turn.from * kPass / engine::kBlockFrames + 3000);
    REQUIRE_FALSE(rig.switches.empty());
    CHECK(rig.switches.front() == Switch {turn.passes * kPass, 0, 1});
    REQUIRE(rig.rowStarts.size() == 2);
    CHECK(rig.rowStarts[1].second == to * 8);
}

TEST_CASE("seq.arranger: a cued pass stays when its row's REPEAT is turned", "[arrangement]")
{
    const int to = GENERATE(6, 2);
    CAPTURE(to);
    const bool playing = GENERATE(false, true);
    CAPTURE(playing);
    SongRig rig;
    std::vector<Row> rows {{0, 0, 8, 1, 0.0f}, {0, 1, 8, 4, 0.0f}};
    setSong(rig, rows);
    if (playing)
        playFromTop(rig);
    rig.run(4);
    rig.seq.locate16th(8 + 2 * 8); // row 2, its third pass: cued, or entered at the next pattern end
    rows[1].repeats = to;
    setSong(rig, rows);
    rig.seq.install(rig.plan.get());
    const int pass = std::min(3, to);
    if (! playing)
    {
        CHECK(rig.seq.songPosition16th() == 8 + (pass - 1) * 8);
        rig.clock.command({engine::TransportCmd::Play, 0.0});
        rig.step();
    }
    else
        rig.run(700); // 8 steps at 120 BPM = 689 blocks
    CHECK(rig.seq.playing().row == 1);
    CHECK(rig.seq.playing().remaining == to - pass + 1);
    CHECK(rig.seq.songPosition16th() == 8 + (pass - 1) * 8);
}

TEST_CASE("seq.arranger: passes a row played while switching was blocked count as played", "[arrangement]")
{
    SongRig rig;
    std::vector<Row> rows {{0, 0, 8, 2, 0.0f}, {0, 1, 8, 1, 0.0f}};
    setSong(rig, rows);
    playFromTop(rig);
    rig.sw.setSwitchable(false); // SAMPLING / EDIT open (SCN-023)
    rig.run(3 * 690);            // in its fourth pass: held in its last one
    CHECK(rig.seq.playing().row == 0);
    CHECK(rig.seq.playing().remaining == 1);
    CHECK(rig.seq.songPosition16th() == 8);
    rig.sw.setSwitchable(true);
    rows[0].repeats = 5;
    setSong(rig, rows);
    rig.seq.install(rig.plan.get());
    CHECK(rig.seq.playing().remaining == 2); // 4 / 5
    rig.run(2 * 690);
    REQUIRE(rig.switches.size() == 1);
    CHECK(rig.switches.front() == Switch {5 * 44100, 0, 1});
}

TEST_CASE("seq.arranger: a list edited while the song plays goes on with the row that plays", "[arrangement]")
{
    using S = EditedSong;
    static constexpr auto N = [](int repeats) { return S::row('N', repeats); };
    static constexpr auto B = [](int repeats) { return S::row('B', repeats); };
    struct Case
    {
        const char* name;
        void (*edit)(S&);
        const char* shown; // right after it
        const char* heard; // the whole song, a letter a pass
    };
    const auto c = GENERATE_REF(values<Case>({
        {"none", [](S&) {}, "2: 3 / 4", "ABBBBCC"},
        {"a row before it", [](S& s) { s.install({s.insertRow(1, N(1))}); }, "3: 3 / 4", "ABBBBCC"},
        {"a copy of it before it", [](S& s) { s.install({s.insertRow(1, B(4))}); }, "3: 3 / 4", "ABBBBCC"},
        {"a row after it", [](S& s) { s.install({s.insertRow(2, N(1))}); }, "2: 3 / 4", "ABBBBNCC"},
        {"the row above deleted", [](S& s) { s.install({s.deleteRow(0)}); }, "1: 3 / 4", "ABBBBCC"},
        {"the row below deleted", [](S& s) { s.install({s.deleteRow(2)}); }, "2: 3 / 4", "ABBBB"},
        {"it is deleted", [](S& s) { s.install({s.deleteRow(1)}); }, "deleted", "ABBBCC"},
        {"deleted, a row of its pattern in its place",
         [](S& s) { s.install({s.insertRow(2, B(2))}); s.install({s.deleteRow(1)}); }, "deleted", "ABBBBBCC"},
        {"deleted and undone", [](S& s) { s.install({s.deleteRow(1)}); s.undo(); }, "2: 3 / 4", "ABBBBCC"},
        {"deleted, the row above deleted, that one undone",
         [](S& s) { s.install({s.deleteRow(1)}); s.install({s.deleteRow(0)}); s.undo(); }, "deleted", "ABBBCC"},
        {"deleted, both rows above deleted, these undone",
         [](S& s) {
             s.install({s.insertRow(0, N(1))});
             for (const int row : {2, 1, 0})
                 s.install({s.deleteRow(row)});
             s.undo();
             s.undo();
         },
         "deleted", "ABBBCC"},
        {"deleted, the next row deleted, that one undone",
         [](S& s) { s.install({s.deleteRow(1)}); s.install({s.deleteRow(1)}); s.undo(); }, "deleted", "ABBBCC"},
        {"deleted, a row put in its place",
         [](S& s) { s.install({s.deleteRow(1)}); s.install({s.insertRow(1, N(1))}); }, "deleted", "ABBBNCC"},
        {"deleted, a row put above",
         [](S& s) { s.install({s.deleteRow(1)}); s.install({s.insertRow(0, N(1))}); }, "deleted", "ABBBCC"},
        {"deleted, the row above deleted",
         [](S& s) { s.install({s.deleteRow(1)}); s.install({s.deleteRow(0)}); }, "deleted", "ABBBCC"},
        {"deleted, the last row moved to its place",
         [](S& s) {
             s.install({s.insertRow(3, N(1))});
             s.install({s.deleteRow(1)});
             s.install({s.moveRow(2, 1)});
         },
         "deleted", "ABBBNCC"},
        {"moved to the top", [](S& s) { s.install({s.moveRow(1, 0)}); }, "1: 3 / 4", "ABBBBACC"},
        {"moved to the end", [](S& s) { s.install({s.moveRow(1, 2)}); }, "3: 3 / 4", "ABBBB"},
        {"the row above moved below it", [](S& s) { s.install({s.moveRow(0, 1)}); }, "1: 3 / 4", "ABBBBACC"},
        {"the row below moved above it", [](S& s) { s.install({s.moveRow(2, 1)}); }, "3: 3 / 4", "ABBBB"},
        {"other rows moved past each other",
         [](S& s) { s.install({s.insertRow(3, N(1))}); s.install({s.moveRow(3, 2)}); }, "2: 3 / 4", "ABBBBNCC"},
        {"several edits in one plan",
         [](S& s) { s.install({s.insertRow(0, N(1)), s.deleteRow(1), s.moveRow(1, 0), s.insertRow(1, N(3))}); },
         "1: 3 / 4", "ABBBBNNNNCC"},
    }));
    CAPTURE(c.name);
    S song({S::row('A', 1), S::row('B', 4), S::row('C', 2)});
    playFromTop(song.rig);
    song.playTo(4);
    REQUIRE(song.shown() == "2: 3 / 4");
    c.edit(song);
    CHECK(song.shown() == c.shown);
    song.playTo(20);
    CHECK(song.heard == c.heard);
    CHECK(song.shown() == "none");
}

TEST_CASE("seq.arranger: the last row deleted while it plays ends the song at the pattern end", "[arrangement]")
{
    const bool loop = GENERATE(false, true);
    const bool known = GENERATE(true, false); // a plan with no edits: the rows of another project
    CAPTURE(loop, known);
    EditedSong song({EditedSong::row('A', 2), EditedSong::row('B', 3)});
    song.rig.seq.setLoop(loop);
    playFromTop(song.rig);
    song.playTo(3);
    REQUIRE(song.shown() == "2: 1 / 3");
    const auto edit = song.deleteRow(1);
    song.install(known ? std::vector<model::RowEdit> {edit} : std::vector<model::RowEdit> {});
    CHECK(song.shown() == "deleted");
    CHECK(song.rig.seq.songPosition16th() == 2 * 8);
    song.rows[0].repeats = 4; // the row before it is played out, whatever its REPEAT becomes
    song.install({});
    song.playTo(5);
    CHECK(song.heard == (loop ? "AABAA" : "AAB"));
    CHECK(song.rig.clock.stops() == (loop ? 0 : 1));
}

TEST_CASE("seq.arranger: a queued row and a cued row are followed when the list is edited", "[arrangement]")
{
    using S = EditedSong;
    static constexpr auto N = [] { return S::row('N', 1); };
    struct Case
    {
        const char* name;
        bool playing; // SHIFT + push while row 1 plays its first pass (queued), or while stopped (cued)
        int row;      // from 1
        void (*edit)(S&);
        const char* heard;
    };
    const auto c = GENERATE_REF(values<Case>({
        {"queued", true, 3, [](S&) {}, "AACD"},
        {"queued, a row put above", true, 3, [](S& s) { s.install({s.insertRow(0, N())}); }, "AACD"},
        {"queued and deleted", true, 3, [](S& s) { s.install({s.deleteRow(2)}); }, "AAD"},
        {"queued, deleted, undone", true, 3, [](S& s) { s.install({s.deleteRow(2)}); s.undo(); }, "AACD"},
        {"queued, deleted, the row above too, that one undone", true, 3,
         [](S& s) { s.install({s.deleteRow(2)}); s.install({s.deleteRow(1)}); s.undo(); }, "AAD"},
        {"the first row queued, a row put above", true, 1, [](S& s) { s.install({s.insertRow(0, N())}); }, "AAAABCD"},
        {"the first row queued and deleted", true, 1, [](S& s) { s.install({s.deleteRow(0)}); }, "ABCD"},
        {"the first row queued, deleted, undone", true, 1, [](S& s) { s.install({s.deleteRow(0)}); s.undo(); },
         "AAAABCD"},
        {"the last row queued and deleted", true, 4, [](S& s) { s.install({s.deleteRow(3)}); }, "AABC"},
        {"the last row queued, deleted, undone", true, 4, [](S& s) { s.install({s.deleteRow(3)}); s.undo(); }, "AAD"},
        {"the last row queued, deleted, undone after the song went on", true, 4,
         [](S& s) { s.install({s.deleteRow(3)}); s.playTo(3); s.undo(); }, "AABCD"},
        {"a new row queued, its insert undone and redone", true, 1,
         [](S& s) {
             s.install({s.insertRow(3, N())});
             s.rig.seq.startFrom(3, true);
             s.undo();
             s.install({s.apply({-1, 3, s.deletions}, N())});
         },
         "AAND"},
        {"the last row queued, another song without it", true, 4, [](S& s) { s.replaceTwice(); }, "AABCD"},
        {"cued", false, 2, [](S&) {}, "BCD"},
        {"cued, the row above deleted", false, 2, [](S& s) { s.install({s.deleteRow(0)}); }, "BCD"},
        {"cued, the row above deleted, undone", false, 2, [](S& s) { s.install({s.deleteRow(0)}); s.undo(); }, "BCD"},
        {"cued and deleted", false, 2, [](S& s) { s.install({s.deleteRow(1)}); }, "CD"},
        {"cued, deleted, undone", false, 2, [](S& s) { s.install({s.deleteRow(1)}); s.undo(); }, "BCD"},
        {"the last row cued and deleted", false, 4, [](S& s) { s.install({s.deleteRow(3)}); }, "AABC"},
        {"the last row cued, deleted, undone", false, 4, [](S& s) { s.install({s.deleteRow(3)}); s.undo(); }, "D"},
        {"the last row cued, another song without it", false, 4, [](S& s) { s.replaceTwice(); }, "AABCD"},
        {"the top of the song stays its top", false, 1, [](S& s) { s.install({s.insertRow(0, N())}); }, "NAABCD"},
    }));
    CAPTURE(c.name);
    S song({S::row('A', 2), S::row('B', 1), S::row('C', 1), S::row('D', 1)});
    if (c.playing)
    {
        playFromTop(song.rig);
        song.playTo(1);
    }
    else
        song.rig.run(4);
    song.rig.seq.startFrom(c.row - 1, c.playing);
    c.edit(song);
    if (! c.playing)
    {
        song.rig.run(4);
        playFromTop(song.rig);
    }
    song.playTo(20);
    CHECK(song.heard == c.heard);
}

TEST_CASE("seq.arranger: a cued pass is of its row, not of the one in its place", "[arrangement]")
{
    EditedSong song({EditedSong::row('A', 4), EditedSong::row('B', 4), EditedSong::row('C', 2)});
    const int row = GENERATE(0, 1);
    const bool playing = GENERATE(false, true);
    const bool undone = GENERATE(false, true);
    CAPTURE(row, playing, undone);
    if (playing)
        playFromTop(song.rig);
    song.rig.run(4);
    song.rig.seq.locate16th(row * 32 + 2 * 8); // its third pass
    song.install({song.deleteRow(row)});
    CHECK((playing || song.rig.seq.songPosition16th() == row * 32));
    if (undone)
        song.undo();
    if (! playing)
        playFromTop(song.rig);
    song.playTo(20);
    const std::string cued = row == 0 ? "AA" : "BB", next = row == 0 ? "BBBBCC" : "CC";
    CHECK(song.heard == (playing ? "A" : "") + (undone ? cued : "") + next);
}

TEST_CASE("seq.arranger: an emptied list leaves the pattern looping, UNDO starts the song at row 1", "[arrangement]")
{
    EditedSong song({EditedSong::row('A', 2), EditedSong::row('B', 2)});
    playFromTop(song.rig);
    song.playTo(3);
    song.install({song.deleteRow(0)});
    song.install({song.deleteRow(0)});
    song.playTo(5);
    CHECK(song.shown() == "none");
    song.undo();
    song.undo();
    song.playTo(20);
    CHECK(song.heard == "AABBBAABB");
}

TEST_CASE("seq.arranger: edits that are all undone leave the song as it was", "[arrangement]")
{
    std::mt19937 rng(11);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    for (int round = 0; round < 60; ++round)
    {
        CAPTURE(round);
        const std::vector<Row> rows {EditedSong::row('A', 1), EditedSong::row('B', 2), EditedSong::row('C', 1),
                                     EditedSong::row('D', 1)};
        EditedSong plain(rows), edited(rows);
        const bool playing = round % 3 != 0;
        const int queued = pick(5); // 4 = none
        for (auto* song : {&plain, &edited})
        {
            if (playing)
            {
                playFromTop(song->rig);
                song->playTo(2);
            }
            else
                song->rig.run(4);
            if (queued < 4)
                song->rig.seq.startFrom(queued, playing);
        }
        for (int i = 0; i < 6; ++i)
        {
            const int count = static_cast<int>(edited.rows.size());
            const int kind = pick(4), from = pick(count), to = pick(count);
            if (kind == 0)
                edited.install({edited.insertRow(pick(count + 1), EditedSong::row('N', 3))});
            else if (kind == 1 && count > 1)
                edited.install({edited.moveRow(from, to)});
            else if (kind == 2 && ! edited.undos.empty())
                edited.undo();
            else if (count > 1)
                edited.install({edited.deleteRow(from)});
        }
        while (! edited.undos.empty())
            edited.undo();
        CHECK(edited.shown() == plain.shown());
        for (auto* song : {&plain, &edited})
        {
            if (! playing)
                playFromTop(song->rig);
            song->playTo(8);
        }
        CHECK(edited.heard == plain.heard);
    }
}

TEST_CASE("seq.arranger: song mode on while playing enters row 1 at the next pattern end", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    rig.seq.setSongMode(false);
    rig.sw.request(3, 7); // stopped: immediate
    rig.run(2);
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.run(100);
    rig.sw.request(4, 4); // a user request pending when song mode comes on: the song wins at the boundary
    rig.seq.setSongMode(true);
    rig.run(2000); // pattern 3.8 (16 steps) ends at 4 quarters = 88 200 frames
    REQUIRE(rig.switches.size() >= 2);
    CHECK(rig.switches[1] == Switch {128 + 88200, 0, 0}); // PLAY at block 2
    CHECK(rig.seq.playing().row == 0);
}

TEST_CASE("seq.arranger: 999 rows play, each on its pass end", "[arrangement]")
{
    SongRig rig;
    std::vector<Row> rows;
    for (int i = 0; i < 999; ++i)
        rows.push_back({i % 3 == 2 ? 1 : 0, i % 2, 8, 1, i == 0 ? 300.0f : 0.0f});
    for (int i = 1; i < 999; ++i)
        if (rows[static_cast<std::size_t>(i)].scene == rows[static_cast<std::size_t>(i - 1)].scene &&
            rows[static_cast<std::size_t>(i)].pattern == rows[static_cast<std::size_t>(i - 1)].pattern)
            rows[static_cast<std::size_t>(i)].pattern = 2; // consecutive rows differ: every row change switches
    setSong(rig, rows);
    playFromTop(rig);
    const auto want = expectRows(rows, 120.0);
    REQUIRE(want.rows.size() == 998);
    rig.run(want.endFrame / 64 + 4);
    CHECK(rig.seq.rowChanges() == 999);
    const auto got = rowSwitches(rig, rows);
    CHECK(got.size() == want.rows.size());
    for (std::size_t i = 0; i < std::min(got.size(), want.rows.size()); ++i)
        if (got[i] != want.rows[i])
            FAIL("row " << want.rows[i].second << " at frame " << got[i].first << ", expected " << want.rows[i].first);
    CHECK(rig.clock.stops() == 1);
    for (const auto& [row, pos] : rig.rowStarts)
        if (pos != rig.plan->startPpq16[static_cast<std::size_t>(row)])
            FAIL("row " << row << " starts at sixteenth " << pos);
}

TEST_CASE("seq.arranger: while switching is blocked a row that needs a switch holds", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.sw.setSwitchable(false); // SAMPLING / EDIT open (SCN-023)
    rig.run(6000);
    CHECK(rig.switches.size() <= 1); // the cue before PLAY at most
    CHECK(rig.seq.playing().row == 0);
    rig.sw.setSwitchable(true);
    rig.run(1400); // the next pass end (16 steps at 120 BPM = 1 378 blocks)
    CHECK(rig.seq.playing().row == 1);
}

TEST_CASE("seq.arranger: the plan is built from the project's arrangement and pattern lengths", "[arrangement]")
{
    auto project = model::newProject();
    project->scenes[0].patterns[1].length = 8;
    project->scenes[2].patterns[3].length = 64;
    auto& rows = project->arrangement.sections;
    rows.push_back({.scene = 0, .pattern = 1, .repeats = 3, .bpm = 140.0});
    rows.push_back({.scene = 2, .pattern = 3, .repeats = 0}); // repeats clamped to 1, "--"
    rows.push_back({.scene = 0, .pattern = 0, .repeats = 500, .bpm = 0.0}); // clamped to 99; BPM 0 = "--"
    auto plan = std::make_unique<es::ArrangementPlan>();
    es::buildArrangementPlan(*project, *plan);
    REQUIRE(plan->count == 3);
    CHECK(plan->rows[0].scene == 0);
    CHECK(plan->rows[0].pattern == 1);
    CHECK(plan->rows[0].repeats == 3);
    CHECK(plan->rows[0].bpm == 140.0f);
    CHECK(plan->rows[1].repeats == 1);
    CHECK(plan->rows[1].bpm == 0.0f);
    CHECK(plan->rows[2].repeats == es::kMaxRepeats);
    CHECK(plan->rows[2].bpm == 0.0f);
    CHECK(plan->startPpq16[0] == 0);
    CHECK(plan->startPpq16[1] == 3 * 8);
    CHECK(plan->startPpq16[2] == 3 * 8 + 64);
    CHECK(plan->startPpq16[3] == 3 * 8 + 64 + es::kMaxRepeats * project->scenes[0].patterns[0].length);
    CHECK(plan->passLength16(0) == 8);
    CHECK(plan->rowAt(30) == 1);
    // An empty arrangement: no song.
    project->arrangement.sections.clear();
    es::buildArrangementPlan(*project, *plan);
    CHECK(plan->count == 0);
    CHECK(plan->rowAt(0) == -1);
}
