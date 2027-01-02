// The pages of a DECK track, its TRACK MENU (gui/screens/trackmenu/DeckDisplay.h) and DECK (DeckScreen.cpp), and
// UTILITY's SONG DATA: what they say in every state of the song, what a finger does on the song, the pad and the keys,
// and that they are drawn again while the song runs. Each state is written as <artifacts>/deck-<state>-<theme>.ppm for a
// person to look at.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/utility/SongDataView.h"
#include "gui/screens/xyfx/XyFxView.h"
#include "gui/screens/xyfx/XyPadSurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using gui::screens::DeckView;

namespace
{
// A song as its picture has it: a kick on every beat, a bass between them, hats on the eighths and a break.
struct Song
{
    static constexpr double kPerSecond = 120, kSeconds = 372.4;
    explicit Song(double known = 1.0)
        : count(static_cast<std::int64_t>(kSeconds * kPerSecond)),
          words(std::make_unique<DeckView::Wave::Word[]>(static_cast<std::size_t>(count)))
    {
        const auto word = [](double low, double mid, double high) {
            const auto byte = [](double v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0, 1.0) * 255.0); };
            return 0x01000000u | byte(high) << 16 | byte(mid) << 8 | byte(low);
        };
        const auto level = [](double t, double share) { return share < 0.06 ? 0.35 : share > 0.45 && share < 0.55 ? 0.3 : 0.8 + 0.1 * std::sin(t); };
        for (std::int64_t i = 0; i < count; ++i)
        {
            const double t = static_cast<double>(i) / kPerSecond, share = t / kSeconds;
            const double beat = std::fmod(t * 2.1, 1.0), eighth = std::fmod(t * 4.2 + 0.5, 1.0), loud = level(t, share);
            const double kick = std::exp(-beat * 5), bass = beat > 0.3 ? 0.45 : 0.1;
            if (share < known)
                words[static_cast<std::size_t>(i)] =
                    word(loud * std::max(kick, bass), loud * (0.35 * std::exp(-beat * 9) + 0.25 + 0.1 * std::sin(t * 9)),
                         loud * 0.4 * std::exp(-eighth * 7));
        }
        for (int i = 0; i < DeckView::Wave::kWhole; ++i)
        {
            const double share = static_cast<double>(i) / DeckView::Wave::kWhole, loud = level(i * 0.7, share);
            if (share < known)
                whole[i] = word(loud * 0.8, loud * 0.45, loud * 0.25);
        }
    }
    DeckView::Wave wave() const { return {words.get(), whole, count, count, kPerSecond}; }
    std::int64_t count;
    std::unique_ptr<DeckView::Wave::Word[]> words;
    DeckView::Wave::Word whole[DeckView::Wave::kWhole] {};
};

struct DeckScreen : snapshot::ShellFixture
{
    explicit DeckScreen(gui::theme::Skin skin)
    {
        shell->state().skin = skin;
        views[std::string(gui::screens::kDeckView)] = &view;
        static const std::array<gui::screens::XyFxEffectInfo, 1> effects {
            {{"FILTER LP", "FILTER", 0, 1, {"FREQUENCY", "RESONANCE"}}}};
        pad.effects = effects;
        views[std::string(gui::screens::kDeckXyView)] = &pad;
        onCommand = [this](const gui::UiCommand& c) {
            sent.push_back(c);
            return true;
        };
        const auto& keys = gui::screens::kDeckXyKeys;
        using K = gui::ColumnSpec::Kind;
        values.own[std::string(keys.x)] = {{.label = "X", .coarseStep = 0.01f}, 0.62f};
        values.own[std::string(keys.y)] = {{.label = "Y", .coarseStep = 0.01f}, 0.4f};
        values.own[std::string(keys.mix)] = {{.label = "DRY / WET", .kind = K::Integer, .maxValue = 100}, 100};
        values.own[std::string(keys.release)] = {{.label = "RELEASE", .kind = K::Integer, .maxValue = 5000}, 10};
        values.own[std::string(keys.hold)] = {{.label = "HOLD", .kind = K::Bool}, 0};
        values.own[std::string(keys.touch)] = {{.label = "TOUCH", .kind = K::Bool}, 0};
        for (const auto axis : {keys.xParam, keys.yParam})
            values.own[std::string(axis)] = {{.label = "PARAM", .kind = K::Integer, .minValue = -2, .maxValue = 11}, -1};
        values.own[std::string(gui::screens::kDeckStripKey)] = {{.label = "STRIP", .kind = K::Enum, .maxValue = 2}, 0};
        slots.trackRoom = 3;
        slots.changes = 1;
        views["fx.slots"] = &slots;
        shell->selectTrack(4);
        values.set("track.type", shell->state().trackScope(), 5);
        values.set("deck.tempo", shell->state().trackScope(), -2.5f);
        auto& t = shell->state().tracks[3];
        t.hasContent = true;
        t.typeBadge = "DECK";
        t.name = "Night Train";
        REQUIRE(shell->open("track.menu"));
        settle();
    }
    void finger(int phase, float x, float y)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = static_cast<std::int16_t>(phase);
        now += 10;
        shell->dispatch(e, now);
    }
    auto times(std::string_view text)
    {
        const auto commands = settle().commands();
        return std::ranges::count_if(
            commands, [&](const auto& c) { return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text; });
    }
    bool drew(std::string_view text) { return times(text) > 0; }
    std::vector<gui::UiCommand> sentOf(std::string_view id) const
    {
        std::vector<gui::UiCommand> out;
        for (const auto& c : sent)
            if (c.id == id)
                out.push_back(c);
        return out;
    }
    void tap(float x, float y)
    {
        finger(gui::touch::kDown, x, y);
        finger(gui::touch::kUp, x, y);
        settle();
    }
    void picture(const std::string& name)
    {
        snapshot::writePpm(snapshot::render(settle()), std::string(APP_ARTIFACT_DIR) + "/deck-" + name + ".ppm");
    }
    DeckView view;
    gui::screens::XyFxView pad;
    gui::screens::FxSlotsView slots;
    std::vector<gui::UiCommand> sent;
};

// The song on the two pages.
constexpr float kMenuMiddle = 464, kMenuNear = 350, kMenuWhole = 456, kFullMiddle = 640, kFullNear = 270, kFullWhole = 335;

DeckView playing(const Song& song)
{
    DeckView v {.state = DeckView::State::Ready, .name = "Night Train", .playing = true, .seconds = 93.1, .length = 372.4,
                .tempo = -2.5, .speed = 0.975, .beat = 1 / 2.1, .downbeat = 0.12, .cue = 90.6, .wave = song.wave(),
                .track = 4, .otherTrack = 7, .otherName = "Slow Boat to Somewhere Far Away"};
    v.hotCues[0] = 0.12, v.hotCues[1] = 92.1, v.hotCues[2] = 94.9, v.hotCues[3] = 186, v.hotCues[9] = 301.5;
    return v;
}
} // namespace

TEST_CASE("snapshot.deck: TRACK MENU and DECK in every state of the song", "[snapshot][deck]")
{
    using gui::theme::Skin;
    using State = DeckView::State;
    const Song song, half(0.4);
    const auto skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    struct Case
    {
        const char* file;
        DeckView view;
        std::vector<std::string_view> says; // on both pages
    };
    auto scratched = playing(song);
    scratched.held = scratched.sync = scratched.quantize = scratched.padActive = true;
    scratched.strip = 2, scratched.key = -3;
    auto looped = playing(song); // four beats, left behind by the song that SLIP keeps going
    looped.loopKeys = looped.markedBar = true;
    looped.loop = {.in = 92.5, .out = 92.5 + 4 * looped.beat, .returning = 95.2, .active = true, .slip = true};
    auto left = playing(song);
    left.loopKeys = true;
    left.loop = {.in = 92.5, .out = 93.4};
    const std::vector<Case> cases {
        {"empty", {}, {"NO SONG", "PLAY", "CUE", "SYNC", "FILTER LP", "HOLD"}},
        {"loading", {.state = State::Loading, .name = "Night Train"}, {"LOADING"}},
        {"failed", {.state = State::Failed, .name = "Night Train", .error = "Two decks play at once: this one stays silent"},
         {"NOT LOADED", "Two decks play at once: this one stays silent"}},
        {"paused", {.state = State::Ready, .name = "Night Train", .length = 372.4, .searching = true, .wave = half.wave()},
         {"PAUSED", "0:00.0", "-6:12.4", "PLAY", "0.00%"}},
        {"playing", playing(song), {"PLAYING", "1:33.1", "-4:39.3", "PAUSE", "122.85", "2"}},
        {"scratch", scratched, {"SCRATCH", "122.85", "-3"}},
        {"loop", looped, {}},
        {"loop-left", left, {"PLAYING"}},
        {"broken", {.state = State::Ready, .name = "Night Train", .error = "The file cannot be read on", .seconds = 12,
                    .length = 372.4, .wave = song.wave()},
         {"0:12.0"}},
        {"waiting", {.state = State::Ready, .name = "Night Train", .playing = true, .waiting = true, .seconds = 3700, .length = 7300},
         {"WAITING", "1:01:40.0", "-1:00:00.0"}},
    };
    for (const auto& c : cases)
        for (const auto page : {std::string_view("track.menu"), gui::screens::kDeckScreen})
        {
            CAPTURE(c.file, page, static_cast<int>(skin));
            DeckScreen fx(skin);
            fx.view = c.view;
            REQUIRE(fx.shell->open(page));
            for (const auto text : c.says)
            {
                CAPTURE(text);
                CHECK(fx.drew(text));
            }
            CHECK(fx.drew("SEQUENCE") == (page == "track.menu"));
            CHECK_FALSE(fx.drew("0 / 6")); // a deck takes three devices
            fx.picture(std::string(page == "track.menu" ? "menu-" : "full-") + c.file + "-" +
                       std::to_string(static_cast<int>(skin)));
        }
}

TEST_CASE("snapshot.deck: SEQUENCE is a key under TRACK MENU's pad, with a song or without", "[snapshot][deck][deck-seq]")
{
    DeckScreen fx(gui::theme::Skin::Classic);
    if (GENERATE(false, true))
        fx.view = {.state = DeckView::State::Ready, .name = "Song", .track = 4};
    REQUIRE(fx.shell->open("track.menu"));
    REQUIRE(fx.drew("SEQUENCE"));
    fx.tap(1078, 576); // the first tap opens it
    CHECK(fx.shell->current().id == "track.sequence");
}

TEST_CASE("snapshot.deck: STOP under MUTE says whether DriftOS's STOP stops the song", "[snapshot][deck][deck-stop]")
{
    DeckScreen fx(GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::CloudPop));
    fx.view = {.state = DeckView::State::Ready, .name = "Song", .track = 4};
    const auto scope = fx.shell->state().trackScope();
    const gui::RectF chip {456, 210, 112, 28};
    const auto shows = [&](std::string_view text) {
        const auto& frame = fx.settle();
        return std::any_of(frame.commands().begin(), frame.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && frame.textOf(c) == text && c.rect.x >= chip.x &&
                   c.rect.x <= chip.right() && c.rect.y >= chip.y - 8 && c.rect.y <= chip.bottom();
        });
    };
    REQUIRE(fx.shell->open("track.menu"));
    CHECK(shows("STOP"));
    CHECK(shows("ON"));
    const auto tap = [&] { fx.tap(chip.x + chip.w / 2, chip.y + chip.h / 2); };
    tap(); // the first one chooses it and binds its knob
    CHECK(fx.values.get(gui::screens::kDeckFollowStopKey, scope) == 1.0f);
    CHECK(fx.drew("STOP BUTTON"));
    tap();
    CHECK(fx.values.get(gui::screens::kDeckFollowStopKey, scope) == 0.0f);
    CHECK(shows("OFF"));
    fx.picture("stop-off");
    tap();
    CHECK(fx.values.get(gui::screens::kDeckFollowStopKey, scope) == 1.0f);
}

TEST_CASE("snapshot.deck: a finger on the whole song aims, and only its lift jumps", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    CAPTURE(full);
    DeckScreen fx(gui::theme::Skin::Classic);
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    const float y = full ? kFullWhole : kMenuWhole, middle = full ? kFullMiddle : kMenuMiddle;
    fx.view = {.state = DeckView::State::Loading, .name = "Night Train"}; // not there yet: nothing to jump in
    fx.settle();
    fx.tap(middle, y);
    CHECK(fx.sentOf(gui::screens::kDeckSeek).empty());

    fx.view = {.state = DeckView::State::Ready, .name = "Night Train", .playing = true, .seconds = 10, .length = 200};
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    CHECK(fx.times("0:10.0") == 2); // the song's time and the SEEK knob
    fx.finger(gui::touch::kDown, 60, y);
    fx.finger(gui::touch::kDrag, middle, y);
    CHECK(fx.times("0:10.0") == 1); // SEEK stays with the song
    CHECK(fx.sentOf(gui::screens::kDeckSeek).empty());
    fx.finger(gui::touch::kUp, middle, y);
    const auto seeks = fx.sentOf(gui::screens::kDeckSeek);
    REQUIRE(seeks.size() == 1);
    CHECK(std::abs(seeks[0].a - gui::screens::kDeckSeekSpan / 2) < gui::screens::kDeckSeekSpan / 200);
    CHECK(fx.times("0:10.0") == 2); // the readout is the song's again
    CHECK(fx.sentOf(gui::screens::kDeckGrab).empty());
}

TEST_CASE("snapshot.deck: on TRACK MENU a tap selects the song, a second one opens DECK, a drag scratches",
          "[snapshot][deck]")
{
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.settle();
    // A finger that wanders as a tap does is a tap.
    fx.finger(gui::touch::kDown, kMenuMiddle, kMenuNear);
    fx.finger(gui::touch::kDrag, kMenuMiddle + 22, kMenuNear - 16);
    fx.finger(gui::touch::kUp, kMenuMiddle + 22, kMenuNear - 16);
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.drew("KEY")); // its knobs
    CHECK(fx.sentOf(gui::screens::kDeckGrab).empty());

    // A drag is a hand on the song, on a selected one too: it does not jump by what a tap may wander.
    fx.finger(gui::touch::kDown, kMenuMiddle, kMenuNear);
    fx.finger(gui::touch::kDrag, kMenuMiddle + 48, kMenuNear);
    REQUIRE(fx.sentOf(gui::screens::kDeckGrab).size() == 1);
    CHECK(fx.sentOf(gui::screens::kDeckGrab)[0].a == 1);
    CHECK(fx.sentOf(gui::screens::kDeckDrag).empty());
    fx.finger(gui::touch::kDrag, kMenuMiddle + 48 - 192, kMenuNear); // 120 pixels to the left: a second onwards
    REQUIRE(fx.sentOf(gui::screens::kDeckDrag).size() == 1);
    CHECK(fx.sentOf(gui::screens::kDeckDrag)[0].a == gui::screens::kDeckDragSpan);
    fx.finger(gui::touch::kUp, kMenuMiddle - 144, kMenuNear);
    REQUIRE(fx.sentOf(gui::screens::kDeckGrab).size() == 2);
    CHECK(fx.sentOf(gui::screens::kDeckGrab)[1].a == 0);
    CHECK(fx.shell->current().id == "track.menu");

    fx.tap(kMenuMiddle, kMenuNear);
    CHECK(fx.shell->current().id == gui::screens::kDeckScreen);
}

TEST_CASE("snapshot.deck: on DECK a tap leaves the song alone, a finger that stays or moves takes it", "[snapshot][deck]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.view.nudge = GENERATE(false, true);
    REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();
    const auto grabs = [&] { return fx.sentOf(kDeckGrab); };
    const auto drags = [&] { return fx.sentOf(kDeckDrag); };
    const auto frame = [&](double ms) { // one of the screen's, so much later
        fx.now += ms;
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
    };
    fx.finger(gui::touch::kDown, kFullMiddle, kFullNear);

    SECTION("a tap, as one wanders on the panel")
    {
        for (const float x : {5.0f, -8.0f, 14.0f, 24.0f})
        {
            fx.finger(gui::touch::kDrag, kFullMiddle + x, kFullNear + 30);
            frame(16);
        }
        fx.finger(gui::touch::kUp, kFullMiddle + 24, kFullNear + 30);
        frame(500);
        CHECK(grabs().empty());
        CHECK(drags().empty());
        CHECK(fx.shell->current().id == kDeckScreen);
    }
    SECTION("one that stays has the song, which moves once the finger moves on")
    {
        fx.view.playing = false;
        fx.finger(gui::touch::kDrag, kFullMiddle + 16, kFullNear);
        frame(100);
        CHECK(grabs().empty());
        CHECK(fx.shell->dirty(fx.now)); // the panel need not report anything: a frame sees that it stays
        frame(100);
        REQUIRE(grabs().size() == 1);
        frame(16);
        CHECK_FALSE(fx.shell->dirty(fx.now));
        CHECK(grabs()[0].a == 1);
        fx.finger(gui::touch::kDrag, kFullMiddle + 8, kFullNear);
        CHECK(drags().empty());
        fx.finger(gui::touch::kDrag, kFullMiddle + 16 - 12 - 19.2f, kFullNear); // 12 pixels further: a tenth of a second
        REQUIRE(drags().size() == 1);
        CHECK(std::abs(drags()[0].a - kDeckDragSpan / 10) <= kDeckDragSpan / 120);
        fx.finger(gui::touch::kDrag, kFullMiddle + 16 - 12, kFullNear); // … and back
        REQUIRE(drags().size() == 2);
        CHECK(std::abs(drags()[1].a) <= kDeckDragSpan / 120);
        fx.finger(gui::touch::kUp, kFullMiddle + 4, kFullNear);
        REQUIRE(grabs().size() == 2);
        CHECK(grabs()[1].a == 0);
    }
    SECTION("one that moves has it at once, and the song does not jump")
    {
        fx.finger(gui::touch::kDrag, kFullMiddle - 32, kFullNear);
        REQUIRE(grabs().size() == 1);
        CHECK(drags().empty());
        fx.finger(gui::touch::kDrag, kFullMiddle - 32 - 192, kFullNear); // 120 pixels: a second onwards
        REQUIRE(drags().size() == 1);
        CHECK(drags()[0].a == kDeckDragSpan);
        fx.finger(gui::touch::kUp, kFullMiddle - 224, kFullNear);
        REQUIRE(grabs().size() == 2);
        CHECK(grabs()[1].a == 0);
    }
    SECTION("the page is left before it has the song")
    {
        REQUIRE(fx.shell->open("track.menu"));
        frame(500);
        CHECK(grabs().empty());
    }
}

TEST_CASE("snapshot.deck: a tap on the whole song jumps to where the finger came down", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    CAPTURE(full);
    constexpr double kLength = 200.1; // half of it is well inside a tenth
    DeckScreen fx(gui::theme::Skin::Classic);
    fx.view = {.state = DeckView::State::Ready, .name = "Night Train", .playing = true, .seconds = 10, .length = kLength};
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    const float y = full ? kFullWhole : kMenuWhole, middle = full ? kFullMiddle : kMenuMiddle;
    const auto seconds = [&] {
        const auto seeks = fx.sentOf(gui::screens::kDeckSeek);
        REQUIRE_FALSE(seeks.empty());
        return seeks.back().a * kLength / gui::screens::kDeckSeekSpan;
    };
    fx.finger(gui::touch::kDown, middle, y);
    fx.finger(gui::touch::kDrag, middle + 32, y);
    fx.finger(gui::touch::kUp, middle + 32, y);
    CHECK(seconds() == Catch::Approx(100.0).margin(0.3));

    fx.finger(gui::touch::kDown, middle, y); // it lies there, then goes on a little: placed as finely as it moves
    fx.now += 200;
    fx.finger(gui::touch::kDrag, middle + 8, y);
    CHECK(fx.drew("1:40.0"));
    fx.finger(gui::touch::kDrag, middle + 32, y);
    fx.finger(gui::touch::kUp, middle + 32, y);
    CHECK(seconds() == Catch::Approx(100.0 + 200.0 * 32 / (full ? 1209.6 : 857.6)).margin(0.3));
}

TEST_CASE("snapshot.deck: a hand lets go when the page is left or a popup takes the finger", "[snapshot][deck]")
{
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    fx.finger(gui::touch::kDown, kFullMiddle, kFullNear);
    fx.finger(gui::touch::kDrag, kFullMiddle + 32, kFullNear);
    REQUIRE(fx.sentOf(gui::screens::kDeckGrab).size() == 1);
    REQUIRE(fx.shell->open("track.menu"));
    REQUIRE(fx.sentOf(gui::screens::kDeckGrab).size() == 2);
    CHECK(fx.sentOf(gui::screens::kDeckGrab)[1].a == 0);
    fx.finger(gui::touch::kUp, kFullMiddle, kFullNear);
    fx.settle();

    fx.finger(gui::touch::kDown, 832, 204); // CUE of the TRACK MENU
    REQUIRE(fx.sentOf(gui::screens::kDeckCue).size() == 1);
    CHECK(fx.sentOf(gui::screens::kDeckCue)[0].a == 1);
    REQUIRE(fx.shell->open("home"));
    REQUIRE(fx.sentOf(gui::screens::kDeckCue).size() == 2);
    CHECK(fx.sentOf(gui::screens::kDeckCue)[1].a == 0);
}

TEST_CASE("snapshot.deck: the keys of the header and of DECK", "[snapshot][deck]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.settle();
    fx.tap(664, 204);
    CHECK(fx.sentOf(kDeckPlay).size() == 1);
    fx.tap(832, 204);
    REQUIRE(fx.sentOf(kDeckCue).size() == 2); // down and up
    CHECK(fx.sentOf(kDeckCue)[1].a == 0);
    fx.tap(1000, 204);
    REQUIRE(fx.sentOf(kDeckSyncKey).size() == 1);
    CHECK(fx.sentOf(kDeckSyncKey)[0].a == 1);

    fx.sent.clear();
    REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();
    const auto key = [](int i) { return 62.4f + 118.4f * static_cast<float>(i); };
    fx.tap(key(0), 445);
    CHECK(fx.sentOf(kDeckCue).size() == 2);
    fx.tap(1, 445); // the screen's edge belongs to the key beside it
    CHECK(fx.sentOf(kDeckCue).size() == 4);
    fx.tap(key(1), 445);
    CHECK(fx.sentOf(kDeckPlay).size() == 1);
    fx.tap(key(2), 445);
    CHECK(fx.sentOf(kDeckRestart).size() == 1);
    fx.tap(key(3), 445);
    CHECK(fx.sentOf(kDeckSyncKey).size() == 1);
    const auto scope = fx.shell->state().trackScope();
    const auto next = static_cast<std::uint16_t>(scope + 1);
    for (const auto s : {scope, next})
        for (const auto value : {kDeckQuantizeKey, kDeckNudgeKey})
            fx.values.set(value, s, 0);
    fx.tap(key(4), 445);
    CHECK(fx.values.get(kDeckQuantizeKey, scope) == 1.0f);
    CHECK(fx.values.get(kDeckQuantizeKey, next) == 0.0f); // this track's alone
    fx.tap(key(5), 445);
    CHECK(fx.values.get(kDeckNudgeKey, scope) == 1.0f);
    CHECK(fx.values.get(kDeckNudgeKey, next) == 0.0f);
    fx.tap(key(6), 445);
    CHECK(fx.values.get(kDeckStripKey, scope) == 1.0f);
    CHECK(fx.values.own.find(kDeckStripKey)->second.scope == scope);

    // The hot cues: 1 and 10 of two rows of eight, SHIFT takes one off.
    const auto cue = [](int i) { return 62.4f + 118.4f * static_cast<float>(i % 8); };
    fx.tap(cue(0), 515);
    fx.tap(cue(9), 595);
    fx.shell->state().shift = true;
    fx.tap(cue(9), 595);
    fx.shell->state().shift = false;
    const auto cues = fx.sentOf(kDeckHotCue);
    REQUIRE(cues.size() == 3);
    CHECK((cues[0].a == 0 && cues[0].b == 0));
    CHECK((cues[1].a == 9 && cues[1].b == 0));
    CHECK((cues[2].a == 9 && cues[2].b == 1));
    fx.shell->state().setStepKeyHeld(1, true);
    fx.tap(cue(9), 595);
    fx.shell->state().setStepKeyHeld(1, false);
    const auto assigned = fx.sentOf("slice.selectPad");
    REQUIRE(assigned.size() == 1);
    CHECK(assigned[0].a == 9);
    CHECK(fx.sentOf(kDeckHotCue).size() == 3);

    // The scene's other deck.
    fx.tap(1100, 384);
    CHECK(fx.shell->state().selectedTrack == 7);
    CHECK(fx.shell->current().id == kDeckScreen);
}

TEST_CASE("snapshot.deck: the page says what a finger on the song does, and that a nudge is on", "[snapshot][deck]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.view.strip = 2;
    REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();
    CHECK(fx.drew("JOG"));
    CHECK(fx.drew("SCRATCH"));
    CHECK_FALSE(fx.drew("NUDGE"));
    CHECK(fx.drew("PLAYING"));
    fx.view.nudge = true;
    fx.settle();
    CHECK(fx.drew("NUDGE"));
    CHECK_FALSE(fx.drew("SCRATCH")); // the strip's either
    fx.view.bend = 0.04;
    fx.settle();
    CHECK(fx.drew("NUDGE +"));
    fx.picture("full-nudge");
    fx.view.bend = -0.04;
    fx.settle();
    CHECK(fx.drew("NUDGE -"));
}

TEST_CASE("snapshot.deck: KEY and SEEK are the deck's knobs, the pad's name brings the pad's", "[snapshot][deck]")
{
    using namespace gui::screens;
    const bool full = GENERATE(false, true);
    CAPTURE(full);
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.view.key = 11;
    if (full)
        REQUIRE(fx.shell->open(kDeckScreen));
    else
        fx.tap(kMenuMiddle, kMenuNear);
    fx.settle();
    const auto turn = [&](hal::Control knob, int by) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = knob;
        e.value = static_cast<std::int16_t>(by);
        fx.shell->dispatch(e, fx.now += 200);
    };
    turn(hal::Control::Knob3, 1);
    REQUIRE(fx.sentOf(kDeckKey).size() == 1);
    CHECK(fx.sentOf(kDeckKey)[0].a == 12);
    turn(hal::Control::Knob2, -2);
    REQUIRE(fx.sentOf(kDeckSeekBy).size() == 1);
    CHECK(fx.sentOf(kDeckSeekBy)[0].a == -2);
    CHECK(fx.drew("TEMPO"));

    const float y = full ? 430 : 288;
    fx.tap(1000, y); // the pad's name
    CHECK(fx.drew("FREQUENCY"));
    CHECK_FALSE(fx.drew("SEEK"));
    fx.tap(1000, y);
    CHECK(fx.shell->current().id == kDeckXyScreen);
}

TEST_CASE("snapshot.deck: the pages are drawn again while the song runs, and rest with it", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.view.playing = false;
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now));
    fx.view.playing = true;
    CHECK(fx.shell->dirty(fx.now));
    fx.settle();
    CHECK(fx.shell->dirty(fx.now)); // the song moves on every frame
    fx.view.waiting = true;
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now));
    fx.view.hotCues[5] = 100; // set by a pad
    CHECK(fx.shell->dirty(fx.now));
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now));
    fx.view.held = true; // a hand on it moves it, else it rests
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now));
    fx.view.seconds += 0.05;
    CHECK(fx.shell->dirty(fx.now));
}

TEST_CASE("snapshot.deck: the three devices fit the row under the song, and they open", "[snapshot][deck]")
{
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    DeckScreen fx(skin);
    const Song song;
    fx.view = playing(song);
    constexpr std::string_view names[] = {"DELAY", "PHASER", "FILTER"};
    auto& slots = fx.slots;
    const auto chain = slots.trackOrder;
    for (std::size_t i = 0; i < std::size(names); ++i)
    {
        auto& s = slots.slots[static_cast<std::size_t>(chain[i])];
        s.effect = i % 2 == 0 ? "delay" : "phaser";
        s.name = names[i];
        s.bypass = i == 1;
    }
    ++slots.changes;
    for (const auto name : names)
    {
        CAPTURE(name, static_cast<int>(skin));
        CHECK(fx.drew(name));
    }
    CHECK(fx.drew("3 / 3"));
    CHECK_FALSE(fx.drew("ADD"));
    fx.picture("menu-chain-" + std::to_string(static_cast<int>(skin)));
    fx.tap(180 + 2 * 126 + 60, 576); // the last device
    CHECK(fx.shell->current().id == "track.rack");
    CHECK(fx.shell->state().rackSlot == chain[2]);
}

TEST_CASE("snapshot.deck: MIXER and LFO open from the row under the song", "[snapshot][deck]")
{
    for (const auto& [x, page] : {std::pair {668.0f, std::string_view("mixer")}, std::pair {816.0f, std::string_view("track.lfo")}})
    {
        DeckScreen fx(gui::theme::Skin::Classic);
        for (int tap = 0; tap < 2; ++tap) // the first one takes the focus
            fx.tap(x, 576);
        CHECK(fx.shell->current().id == page);
    }
}

TEST_CASE("snapshot.deck: a tap on an empty deck opens BROWSE", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    DeckScreen fx(gui::theme::Skin::Classic);
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    SECTION("the song's place") { fx.tap(full ? kFullMiddle : kMenuMiddle, full ? kFullNear : kMenuNear); }
    SECTION("CUE") { full ? fx.tap(87, 445) : fx.tap(832, 204); }
    CHECK(fx.shell->current().id == "track.browse");
    CHECK(fx.sentOf(gui::screens::kDeckSeek).empty());
    CHECK(fx.sentOf(gui::screens::kDeckCue).empty());
}

TEST_CASE("snapshot.deck: DECK XY is the deck's own pad", "[snapshot][deck]")
{
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    DeckScreen fx(skin);
    const Song song;
    fx.view = playing(song);
    REQUIRE(fx.shell->open(gui::screens::kDeckXyScreen));
    CHECK(fx.drew("FILTER LP"));
    CHECK(fx.drew("Night Train"));
    CHECK_FALSE(fx.drew("OUTPUT"));
    CHECK(fx.drew("DRY / WET")); // its knobs
    fx.picture("xy-" + std::to_string(static_cast<int>(skin)));
}

TEST_CASE("snapshot.deck: Marble uses the same gentle launch speed on the master and all deck pads", "[snapshot][deck]")
{
    using namespace gui::screens;
    const auto page = GENERATE(std::string_view("track.menu"), kDeckScreen, kDeckXyScreen, std::string_view("xyfx"));
    const bool master = page == "xyfx", large = master || page == kDeckXyScreen;
    const auto& keys = master ? kXyFxKeys : kDeckXyKeys;
    CAPTURE(page);
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    fx.views[std::string(keys.view)] = &fx.pad;
    fx.values.own[std::string(keys.touch)] = {{.label = "TOUCH", .kind = gui::ColumnSpec::Kind::Bool}, 0};
    fx.values.own[std::string(keys.marble)] = {{.label = "MARBLE", .kind = gui::ColumnSpec::Kind::Bool}, 1};
    float speed = 0;
    fx.pad.fling = [&](float vx, float vy) {
        speed = vx;
        CHECK(vy == 0.0f);
    };
    if (page != "track.menu")
        REQUIRE(fx.shell->open(page));
    fx.settle();

    const int start = large ? 212 : 624;
    int startMs = 1000;
    const auto sample = [&](std::int16_t phase, int dx, int ms) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(start + dx);
        e.y = page == kDeckScreen ? 336 : 240;
        e.timeNs = (startMs + ms) * 1'000'000LL;
        fx.shell->dispatch(e, fx.now);
    };
    const auto swipe = [&] {
        sample(gui::touch::kDown, 0, 0);
        REQUIRE(fx.values.get(keys.touch, 0) == 1.0f);
        for (int i = 1; i <= 50; ++i)
            sample(gui::touch::kDrag, 2 * i, 3 * i);
    };
    swipe();
    sample(gui::touch::kUp, 100, 156);
    CHECK(fx.values.get(keys.touch, 0) == 0.0f);
    // Both measure the last 30 pixels in 45 ms. Five pixels beyond tap slop gives 20% speed.
    const float width = large ? 600.0f : (page == kDeckScreen ? 198 * gui::touch::kToCanvas : 340.0f);
    const float travelPx = (width - 30.0f) / gui::touch::kToCanvas;
    CHECK(speed * travelPx == Catch::Approx(0.2f * 30.0f / 0.045f).margin(0.1));

    // A small reversal at lift masks the flick in the short history. Only the master retries it.
    speed = 0;
    startMs += 200;
    swipe();
    sample(gui::touch::kDrag, 92, 153);
    sample(gui::touch::kUp, 92, 159);
    CHECK((speed > 0.0f) == master);
}

TEST_CASE("snapshot.deck: the small pad's marker stays on it, and its walls are the full range", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    CAPTURE(full);
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    fx.settle();
    const gui::RectF pad = full ? gui::RectF {598 * 1.6f, 258 * 1.6f + 44, 198 * 1.6f, 140 * 1.6f - 44}
                                 : gui::RectF {908, 312, 340, 224};
    const auto& keys = gui::screens::kDeckXyKeys;
    for (const bool high : {false, true})
    {
        fx.finger(gui::touch::kDown, high ? pad.x + pad.w - 2 : pad.x + 2, high ? pad.y + 2 : pad.y + pad.h - 2);
        CHECK(fx.values.get(keys.x, 0) == (high ? 1.0f : 0.0f));
        CHECK(fx.values.get(keys.y, 0) == (high ? 1.0f : 0.0f));
        const auto commands = fx.settle().commands();
        const auto ring = std::ranges::find_if(commands, [](const auto& c) {
            return c.op == gui::DrawCmd::Op::Stroke && c.rect.w == 30 && c.rect.h == 30;
        });
        REQUIRE(ring != commands.end());
        CHECK((ring->rect.x >= pad.x && ring->rect.right() <= pad.x + pad.w));
        CHECK((ring->rect.y >= pad.y && ring->rect.bottom() <= pad.y + pad.h));
        fx.finger(gui::touch::kUp, pad.x + 2, pad.y + 2);
    }
}

TEST_CASE("snapshot.deck: SONG DATA selects rows and asks before it deletes", "[snapshot][deck]")
{
    using namespace gui::screens;
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    DeckScreen fx(skin);
    SongDataView data;
    fx.views[std::string(kSongDataView)] = &data;
    fx.sent.clear();
    REQUIRE(fx.shell->open(kSongDataScreen));
    CHECK(fx.drew("READING"));
    CHECK(fx.sentOf(kSongDataRead).size() == 1); // it asks for the list once, as it opens
    data.ready = true;
    ++data.changes;
    CHECK(fx.drew("NO SONG DATA"));
    fx.tap(1100, 594); // DELETE: nothing to delete
    CHECK_FALSE(fx.shell->popupOpen());

    for (int i = 0; i < 11; ++i)
        data.songs.push_back({.name = i == 2 ? "A Song With a Very Long Name That Has No Room in Its Column at All (Extended Mix)"
                                             : "Song " + std::to_string(i + 1),
                              .seconds = 200.0 + 31 * i, .bpm = i == 4 ? 0 : 118.0 + i, .hotCues = i % 4,
                              .bytes = 90'000ull + 30'000ull * static_cast<unsigned>(i), .found = i % 5 != 3, .loaded = i == 1});
    data.songs[3].marked = data.songs[8].marked = true;
    ++data.changes;
    CHECK(fx.shell->dirty(fx.now));
    CHECK(fx.drew("11 songs \xC2\xB7 2.6 MB"));
    CHECK(fx.drew("SELECT NOT FOUND (2)"));
    CHECK(fx.drew("DELETE (2)"));
    CHECK(fx.drew("LOADED"));
    fx.picture("songs-" + std::to_string(static_cast<int>(skin)));

    fx.tap(300, 200 + 44 * 3.5f);
    REQUIRE(fx.sentOf(kSongDataMark).size() == 1);
    CHECK(fx.sentOf(kSongDataMark)[0].a == 3);
    CHECK(fx.sentOf(kSongDataMark)[0].b == 0);
    fx.finger(gui::touch::kDown, 300, 500); // a drag scrolls and selects nothing
    fx.finger(gui::touch::kDrag, 300, 380);
    fx.finger(gui::touch::kUp, 300, 380);
    CHECK(fx.sentOf(kSongDataMark).size() == 1);
    CHECK(fx.drew("Song 11"));
    fx.tap(640, 594);
    REQUIRE(fx.sentOf(kSongDataMarkAll).size() == 1);
    CHECK(fx.sentOf(kSongDataMarkAll)[0].a == SongDataView::NotFound);
    fx.tap(1100, 594);
    CHECK(fx.shell->popupOpen());
    CHECK(fx.sentOf(kSongDataDelete).empty());
    CHECK(fx.drew("Delete the data of 2 songs?"));
    if (skin == Skin::Classic)
        fx.picture("songs-ask");
}

TEST_CASE("snapshot.deck: a hand and a pad let go before another track is selected", "[snapshot][deck]")
{
    using namespace gui::screens;
    const bool full = GENERATE(false, true);
    CAPTURE(full);
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    if (full)
        REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();
    int during = 0; // the track that was selected as the hand let go
    fx.onCommand = [&](const gui::UiCommand& c) {
        if (c.id == kDeckGrab && c.a == 0)
            during = fx.shell->state().selectedTrack;
        return true;
    };
    const float y = full ? kFullNear : kMenuNear, x = full ? kFullMiddle : kMenuMiddle;
    fx.finger(gui::touch::kDown, x, y);
    fx.finger(gui::touch::kDrag, x + 60, y);
    fx.shell->selectTrack(9);
    CHECK(during == 4);
    fx.finger(gui::touch::kUp, x + 60, y);
    fx.settle();

    fx.shell->selectTrack(4);
    fx.settle();
    for (const bool page : {false, true}) // the small pad, and the pad's own page
    {
        CAPTURE(page);
        if (page)
            REQUIRE(fx.shell->open(kDeckXyScreen));
        fx.settle();
        page ? fx.finger(gui::touch::kDown, 500, 400) : fx.finger(gui::touch::kDown, 1080, full ? 540 : 460);
        REQUIRE(fx.values.get(kDeckXyKeys.touch, 0) == 1.0f);
        fx.shell->selectTrack(9);
        CHECK(fx.values.get(kDeckXyKeys.touch, 0) == 0.0f);
        fx.finger(gui::touch::kUp, 500, 400);
        fx.shell->selectTrack(4);
    }
}

TEST_CASE("snapshot.deck: DECK with a track of another type selected says so, and leads to its page", "[snapshot][deck]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    REQUIRE(fx.shell->open(kDeckScreen));
    CHECK(fx.drew("NO SONG"));
    CHECK_FALSE(fx.drew("NO DECK TRACK"));
    fx.values.set("track.type", fx.shell->state().trackScope(), 0);
    fx.shell->state().tracks[3].typeBadge = "SMPL";
    REQUIRE(fx.shell->open("home"));
    REQUIRE(fx.shell->open(kDeckScreen));
    CHECK(fx.drew("NO DECK TRACK"));
    fx.picture("full-no-deck");
    fx.tap(kFullMiddle, kFullNear);
    CHECK(fx.shell->current().id == "track.menu");
}

TEST_CASE("snapshot.deck: a long name stays on the deck while its song loads", "[snapshot][deck]")
{
    const bool full = GENERATE(false, true);
    DeckScreen fx(gui::theme::Skin::Classic);
    const std::string name = "A Song With a Very Long Name That Has No Room at All on Either of the Pages (The Extended Mix of "
                             "the Mix That Was Extended Before, as Played on the Night of the First Snow)";
    fx.view = {.state = DeckView::State::Loading, .name = name};
    if (full)
        REQUIRE(fx.shell->open(gui::screens::kDeckScreen));
    const auto commands = fx.settle().commands();
    const auto line = std::ranges::find_if(commands, [&](const auto& c) {
        return c.op == gui::DrawCmd::Op::Text && c.rect.y > 220 && fx.dl.textOf(c) == name;
    });
    REQUIRE(line != commands.end());
    CHECK(line->align == gui::Align::Left);
    CHECK(line->textClip.left >= 16);
    CHECK(line->textClip.right > line->textClip.left + 400);
    CHECK(line->textClip.right <= (full ? 1264 : 892));
    CHECK(line->rect.x == line->textClip.left);
    fx.picture(full ? "full-loading-long" : "menu-loading-long");
}

TEST_CASE("snapshot.deck: SONG DATA keeps its keys when the list gets shorter under the focus", "[snapshot][deck]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    SongDataView data;
    fx.views[std::string(kSongDataView)] = &data;
    data.ready = true;
    for (int i = 0; i < 8; ++i)
        data.songs.push_back({.name = "Song " + std::to_string(i + 1), .seconds = 200, .bytes = 90'000, .found = true, .marked = i > 1});
    ++data.changes;
    REQUIRE(fx.shell->open(kSongDataScreen));
    fx.tap(300, 200 + 44 * 6.5f); // the seventh has the focus
    data.songs.resize(2); // the rest was deleted
    ++data.changes;
    fx.settle();
    CHECK(fx.drew("Song 2"));
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Press;
    e.control = hal::Control::SelectorPush;
    e.value = 1;
    fx.sent.clear();
    fx.shell->dispatch(e, fx.now += 200);
    CHECK(fx.sentOf(kSongDataMark).empty()); // no row that is not there
}

TEST_CASE("snapshot.deck: SHIFT + turn goes through SONG DATA by the screenful and stops at its keys",
          "[snapshot][deck][fast-scroll]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    SongDataView data;
    fx.views[std::string(kSongDataView)] = &data;
    data.ready = true;
    for (int i = 0; i < 11; ++i)
        data.songs.push_back({.name = "Song " + std::to_string(i + 1), .seconds = 200, .bytes = 90'000, .found = true});
    ++data.changes;
    REQUIRE(fx.shell->open(kSongDataScreen));
    fx.settle();
    const auto send = [&](hal::ControlEvent::Kind kind, hal::Control control, int value) {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = control;
        e.value = static_cast<std::int16_t>(value);
        fx.shell->dispatch(e, fx.now += 200);
    };
    const auto turn = [&](int detents) {
        send(hal::ControlEvent::Kind::Press, hal::Control::Shift, 1);
        send(hal::ControlEvent::Kind::Turn, hal::Control::Selector, detents);
        send(hal::ControlEvent::Kind::Release, hal::Control::Shift, 0);
    };
    const auto marked = [&] { // the row that a push selects, -1 = none
        fx.sent.clear();
        send(hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1);
        const auto sent = fx.sentOf(kSongDataMark);
        return sent.empty() ? -1 : sent[0].a;
    };
    CHECK(marked() == 0);
    turn(1);
    CHECK(marked() == 8); // eight rows on
    turn(1);
    CHECK(marked() == -1);
    CHECK(fx.sentOf(kSongDataMarkAll).size() == 1); // the first key, SELECT ALL
    turn(-1);
    CHECK(marked() == 3);
    turn(-3);
    CHECK(marked() == 0); // the first row: no wrap
}

TEST_CASE("snapshot.deck: LOOPS puts the loop keys in the hot cues' places", "[snapshot][deck][loop]")
{
    using namespace gui::screens;
    using Loop = base::LoopAction;
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    REQUIRE(fx.shell->open(kDeckScreen));
    const auto at = [](int i) { return 62.4f + 118.4f * static_cast<float>(i % 8); };
    const auto press = [&](int i) { i < 6 ? fx.tap(82 + 158 * static_cast<float>(i), 515) : fx.tap(at(i - 6), 595); };
    constexpr float back = 1139, ahead = 1222; // the jumps, on the song
    CHECK(fx.drew("LOOPS"));
    CHECK_FALSE(fx.drew("LOOP IN"));
    fx.tap(at(7), 445);
    REQUIRE(fx.sentOf(kDeckBank).size() == 1);
    CHECK(fx.sentOf(kDeckBank)[0].a == 1);
    fx.view.loopKeys = true;
    for (const auto text : {"LOOP IN", "LOOP OUT", "HALVE", "DOUBLE", "RELOOP", "SLIP", "-4", "+4", "1/4 BEAT", "1/2 BEAT",
                            "1 BEAT", "2 BEATS", "4 BEATS", "8 BEATS", "16 BEATS", "32 BEATS", "HOT", "CUES"})
    {
        CAPTURE(text);
        CHECK(fx.drew(text));
    }

    // Without a loop there is nothing to end, to change or to start again.
    for (int i = 0; i < 14; ++i)
        press(i);
    fx.tap(back, 184), fx.tap(ahead, 184);
    CHECK(fx.sentOf(kDeckGrab).empty()); // no hand on the song under them
    auto loops = fx.sentOf(kDeckLoop);
    REQUIRE(loops.size() == 10);
    CHECK(loops[0].a == static_cast<int>(Loop::In));
    CHECK(loops[1].a == static_cast<int>(Loop::Slip));
    for (std::size_t i = 0; i < 8; ++i)
    {
        CHECK(loops[i + 2].a == static_cast<int>(Loop::Auto));
        CHECK(loops[i + 2].b == 2 << i);
    }
    auto jumps = fx.sentOf(kDeckJump);
    REQUIRE(jumps.size() == 2);
    CHECK((jumps[0].a == -4 && jumps[1].a == 4));
    CHECK(fx.sentOf(kDeckHotCue).empty());
    fx.shell->state().shift = true;
    CHECK((fx.drew("-16") && fx.drew("+16")));
    fx.tap(back, 184);
    fx.shell->state().shift = false;
    CHECK(fx.sentOf(kDeckJump).back().a == -16);
    fx.view.loopKeys = false; // beside the hot cues too
    fx.tap(ahead, 184);
    CHECK(fx.sentOf(kDeckJump).back().a == 4);
    fx.view.loopKeys = true;

    fx.view.loop = {.in = 92.5};
    CHECK(fx.drew("SET LOOP OUT"));
    press(1);
    CHECK(fx.sentOf(kDeckLoop).back().a == static_cast<int>(Loop::Out));
    fx.view.loop = {.in = 92.5, .out = 92.5 + 4 * fx.view.beat, .active = true};
    CHECK(fx.drew("LOOP 4"));
    fx.view.held = true; // a hand on it comes first
    CHECK(fx.drew("SCRATCH"));
    CHECK_FALSE(fx.drew("LOOP 4"));
    fx.view.held = false;
    CHECK(fx.drew("EXIT"));
    CHECK_FALSE(fx.drew("RELOOP"));
    for (const auto& [i, action] : {std::pair {2, Loop::Half}, std::pair {3, Loop::Double}, std::pair {4, Loop::Reloop}})
    {
        press(i);
        CHECK(fx.sentOf(kDeckLoop).back().a == static_cast<int>(action));
    }
    fx.view.loop.active = false, fx.view.loop.slip = true;
    CHECK(fx.drew("RELOOP"));
    CHECK(fx.times("SLIP") == 2); // its key, and over the time left
    fx.view.loop.error = base::LoopError::Long;
    CHECK(fx.drew("TOO LONG"));

    // Without beats the marks by hand and SLIP are left.
    fx.view.loop = {};
    fx.view.beat = 0;
    fx.sent.clear();
    for (int i = 0; i < 14; ++i)
        press(i);
    fx.finger(gui::touch::kDown, back, 184);
    fx.finger(gui::touch::kDrag, back - 200, 184);
    fx.finger(gui::touch::kUp, back - 200, 184);
    CHECK(fx.sentOf(kDeckGrab).empty());
    CHECK(fx.sentOf(kDeckLoop).size() == 2);
    CHECK(fx.sentOf(kDeckJump).empty());
}

TEST_CASE("snapshot.deck: a finger on a hot cue ends it, and SET 1 moves the bar", "[snapshot][deck][loop]")
{
    using namespace gui::screens;
    DeckScreen fx(gui::theme::Skin::Classic);
    const Song song;
    fx.view = playing(song);
    REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();
    fx.finger(gui::touch::kDown, 68, 515);
    CHECK(fx.sentOf(kDeckHotCue).size() == 1);
    fx.finger(gui::touch::kDrag, 300, 300);
    CHECK(fx.sentOf(kDeckHotCueUp).empty());
    fx.finger(gui::touch::kUp, 300, 300);
    CHECK(fx.sentOf(kDeckHotCueUp).size() == 1);
    CHECK(fx.sentOf(kDeckGrab).empty());
    // … and leaving the page with it.
    fx.finger(gui::touch::kDown, 68, 515);
    REQUIRE(fx.shell->open("track.sequence"));
    CHECK(fx.sentOf(kDeckHotCueUp).size() == 2);
    REQUIRE(fx.shell->open(kDeckScreen));
    fx.settle();

    fx.tap(457, 384);
    REQUIRE(fx.sentOf(kDeckBeatOne).size() == 1);
    CHECK(fx.sentOf(kDeckBeatOne)[0].a == 0);
    fx.shell->state().shift = true;
    CHECK(fx.drew("RESET 1"));
    fx.tap(457, 384); // it is as it was found
    CHECK(fx.sentOf(kDeckBeatOne).size() == 1);
    fx.view.markedBar = true;
    fx.tap(457, 384);
    REQUIRE(fx.sentOf(kDeckBeatOne).size() == 2);
    CHECK(fx.sentOf(kDeckBeatOne)[1].a == 1);
    fx.shell->state().shift = false;
    fx.view.beat = 0;
    fx.tap(457, 384);
    CHECK(fx.sentOf(kDeckBeatOne).size() == 2);
}
