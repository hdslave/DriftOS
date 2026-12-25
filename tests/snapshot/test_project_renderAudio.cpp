// RENDER AUDIO against v1's frame (tests/snapshot/v1/project_renderAudio.dl): the target toggles (OUT1-2 MASTER on),
// RENDER MODE / REMAINDER / DESTINATION, the summary and RENDER, and the REPEATS / BIT DEPTH / NORMALIZE strip served
// as screen-local columns (RenderColumns.h), with no render host, opened from HOME.
#include "gui/core/Touch.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace
{
snapshot::LocalColumn renderColumn(std::string_view key)
{
    return {gui::screens::renderColumn(key), gui::screens::renderDefault(key)};
}
} // namespace

TEST_CASE("snapshot.project_renderAudio: RENDER AUDIO is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto d = fx.against("project_renderAudio");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.project_renderAudio: MIX sits as far above its toggles as INDIVIDUAL TRACKS above theirs",
          "[snapshot]")
{
    // MIX was 4 lpx nearer its toggles (y 212) than INDIVIDUAL TRACKS to theirs (y 316): it sat on the buttons.
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto& dl = fx.settle();
    float mix = -1, individual = -1;
    for (const auto& c : dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Text)
            continue;
        if (dl.textOf(c) == "MIX")
            mix = c.rect.y;
        else if (dl.textOf(c) == "INDIVIDUAL TRACKS")
            individual = c.rect.y;
    }
    REQUIRE(mix > 0);
    REQUIRE(individual > 0);
    CHECK(212 - mix == 316 - individual);
}

TEST_CASE("snapshot.project_renderAudio: OUT1-2 and MASTER share the room under the lamp evenly", "[snapshot]")
{
    // The two lines sat 16 lpx apart, 5 lpx between their capitals and 9 and 12 lpx above and below. Measured on the
    // pixels of the OUT1-2 MASTER toggle (32, 212, 180 × 60; its lamp ends at y 223), at both atlas scales: the clear
    // rows above, between and below the ink (9, 7 and 8 lpx at scale 1 on 2026-12-08) differ by two pixels at most.
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto& dl = fx.settle();
    for (const float scale : {1.0f, 0.625f})
    {
        CAPTURE(scale);
        const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
        const auto img = snapshot::render(dl, w, h);
        const auto at = [&](float lpx) { return static_cast<int>(lpx * scale); };
        const std::uint32_t face = img.px[static_cast<std::size_t>(at(268) * w + at(40))];
        std::vector<int> inked;
        for (int y = at(224); y < at(272); ++y)
        {
            bool ink = false;
            for (int x = at(44); x < at(200); ++x)
                ink |= img.px[static_cast<std::size_t>(y * w + x)] != face;
            if (ink)
                inked.push_back(y);
        }
        REQUIRE(inked.size() > 4);
        int split = 0; // the first row of the second line
        for (std::size_t i = 1; i < inked.size(); ++i)
            if (inked[i] > inked[i - 1] + 1)
                split = static_cast<int>(i);
        REQUIRE(split > 0);
        const float px = 1 / scale; // lpx per pixel
        const float above = (inked.front() - 223 * scale) * px;
        const float between = (inked[static_cast<std::size_t>(split)] - inked[static_cast<std::size_t>(split) - 1] - 1) * px;
        const float below = (272 * scale - inked.back() - 1) * px;
        INFO("above " << above << " between " << between << " below " << below << " lpx");
        CHECK(std::max({above, between, below}) - std::min({above, between, below}) <= 2 * px + 0.5f);
        CHECK(between >= 6);
    }
}

namespace
{
class FakeRenders final : public gui::screens::RenderHost
{
public:
    std::vector<std::string> sticks;
    std::vector<int> started; // the destination of each batch
    gui::screens::RenderRequest asked; // the last batch
    std::uint16_t song = 0; // the tracks the song has something on
    int chosen = -1;
    bool start(const gui::screens::RenderRequest& r) override
    {
        started.push_back(r.destination);
        asked = r;
        const int finished = status_.finished;
        status_ = {};
        status_.finished = finished;
        status_.busy = true;
        status_.count = 1;
        return true;
    }
    void loads(bool on) { status_.loading = on; }
    void misses(std::vector<std::string> what) { status_.missing = std::move(what); }
    void wrote() { status_.written = ++status_.index; }
    void fail(std::string why)
    {
        status_.failed = true;
        status_.error = std::move(why);
        end();
    }
    void end()
    {
        status_.busy = false;
        ++status_.finished;
    }
    void cancel() override { end(); }
    const gui::screens::RenderStatus& status() const override { return status_; }
    int free = 1;
    int freeTracks(int) const override { return free; }
    std::uint16_t songTracks() const override { return song; }
    std::string_view destinationName(bool external) const override
    {
        return external ? std::string_view("USB / Samples / RenderedAudio") : std::string_view("Library / RenderedAudio");
    }
    std::vector<std::string> usbTargets(std::string& why) override
    {
        if (sticks.empty())
            why = "No USB stick: insert one to render to it";
        return sticks;
    }
    void chooseUsbTarget(int index) override { chosen = index; }

private:
    gui::screens::RenderStatus status_;
};

struct RenderPage
{
    snapshot::LocalFixture fx {&renderColumn};
    FakeRenders renders;
    gui::screens::RenderView view {&renders};

    RenderPage()
    {
        fx.base.views["render"] = &view;
        REQUIRE(fx.shell->open("project.renderAudio"));
        fx.settle();
    }
    ~RenderPage() // the page keeps its choices for the session: the other tests start from the first ones
    {
        tap(880, 436); // LIBRARY
        send(hal::ControlEvent::Kind::Turn, hal::Control::Selector, -99);
    }
    void send(hal::ControlEvent::Kind kind, hal::Control control, std::int16_t value)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = control;
        e.value = value;
        dispatch(e);
    }
    void tap(float x, float y)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        for (const auto value : {gui::touch::kDown, gui::touch::kUp})
        {
            e.value = static_cast<std::int16_t>(value);
            dispatch(e);
        }
    }
    void push()
    {
        send(hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 0);
        send(hal::ControlEvent::Kind::Release, hal::Control::SelectorPush, 0);
        fx.settle();
    }
    bool shows(std::string_view text)
    {
        fx.now += 300; // a popup has come in, and a message has not gone yet
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
        const auto& dl = fx.dl;
        return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
                           { return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text; });
    }
    void external() { tap(1036, 436); }
    void end()
    {
        renders.end();
        fx.settle(); // the progress box closes, then the page takes touches again
        fx.settle();
    }
    void render() { tap(1168, 564); }

private:
    void dispatch(const hal::ControlEvent& e)
    {
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
};
} // namespace

TEST_CASE("snapshot.project_renderAudio: EXTERNAL renders to a USB stick", "[snapshot][external]")
{
    RenderPage page;
    page.render();
    CHECK(page.shows("RENDERING"));
    CHECK(page.renders.started == std::vector<int> {0}); // LIBRARY asks for no stick
    CHECK(page.renders.chosen == -1);
    page.end();
    page.external();
    CHECK(page.shows("1 file \xE2\x86\x92 USB / Samples / RenderedAudio"));

    page.render();
    CHECK(page.shows("No USB stick: insert one to render to it"));
    CHECK(page.renders.started.size() == 1);

    page.renders.sticks = {"USB"};
    page.render();
    CHECK(page.renders.chosen == 0);
    CHECK(page.renders.started == std::vector<int> {0, 1});
    CHECK(page.shows("RENDERING"));
    page.end();

    page.renders.sticks = {"USB", "USB 2"};
    page.render();
    CHECK(page.shows("RENDER TO"));
    CHECK(page.shows("USB 2"));
    CHECK(page.renders.started.size() == 2); // it waits for the choice
    page.send(hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1);
    page.push();
    CHECK(page.renders.chosen == 1);
    CHECK(page.renders.started == std::vector<int> {0, 1, 1});
    page.end();
}

TEST_CASE("snapshot.project_renderAudio: the box says what a batch still does, and keeps why it failed", "[snapshot][external]")
{
    RenderPage page;
    page.render();
    CHECK(page.shows("File 1 of 1"));
    page.renders.wrote(); // the file is there, the project's recovery copy is not yet
    CHECK(page.shows("Backing up the project"));
    page.end();

    page.render();
    page.renders.fail("The USB stick is read-only");
    CHECK(page.shows("RENDER FAILED"));
    CHECK(page.shows("The USB stick is read-only"));
    page.fx.now += 10000; // longer than any toast
    CHECK(page.shows("The USB stick is read-only"));
}

TEST_CASE("snapshot.project_renderAudio: a render says that it loads samples, and names what is missing", "[snapshot][song]")
{
    RenderPage page;
    page.render();
    page.renders.loads(true);
    CHECK(page.shows("Loading samples"));
    page.renders.loads(false);
    CHECK(page.shows("File 1 of 1"));
    page.renders.wrote();
    page.renders.misses({"Scene 2, track 7: Kick", "Scene 3, track 1: its FREEZE", "Scene 3, track 2: Hat",
                         "Scene 4, track 1: Snare", "Scene 4, track 9: Ride"});
    page.end();
    CHECK(page.shows("RENDERED WITH GAPS"));
    CHECK(page.shows("Missing from the file:"));
    CHECK(page.shows("Scene 2, track 7: Kick"));
    CHECK(page.shows("Scene 3, track 2: Hat"));
    CHECK_FALSE(page.shows("Scene 4, track 1: Snare"));
    CHECK(page.shows("and 2 more"));
}

TEST_CASE("snapshot.project_renderAudio: TO TRACK counts the tracks no step plays", "[snapshot][song]")
{
    RenderPage page;
    page.renders.free = 0;
    page.tap(1190, 436); // TO TRACK
    CHECK(page.shows("Needs 1 empty track without steps, 0 free"));
    page.render();
    CHECK(page.renders.started.empty());
    page.renders.free = 1;
    page.tap(1190, 436);
    CHECK(page.shows("1 file \xE2\x86\x92 empty tracks"));
    // The longest one ends with the RENDER key, inside the page.
    CHECK(snapshot::measure(gui::TextStyleId::Body, "Needs 20 empty tracks without steps, 15 free") <= 1264 - 808);
}

// The song may have a track in another scene that is empty in the one on the screen, and the other way round.
TEST_CASE("snapshot.project_renderAudio: with ARRANGEMENT the tracks are the song's", "[snapshot][song]")
{
    const std::array<gui::screens::ArrangerRow, 2> rows {};
    gui::screens::ArrangerView song;
    song.rows = rows;
    RenderPage page;
    page.fx.base.views["arranger"] = &song;
    page.renders.song = 1u << 1 | 1u << 2; // tracks 2 and 3
    for (int t = 0; t < 4; ++t) // on the screen: tracks 1 and 2
        page.fx.shell->state().tracks[static_cast<std::size_t>(t)].hasContent = t < 2;
    const auto track = [&](int t) { page.tap(122 + 188 * static_cast<float>(t - 1), 550); };
    const auto asked = [&] {
        page.render();
        page.end();
        return page.renders.asked;
    };
    for (int t = 1; t <= 3; ++t)
        track(t);
    CHECK(page.shows("3 files \xE2\x86\x92 Library / RenderedAudio")); // OUT1-2, tracks 1 and 2
    CHECK(asked().tracks == 0b011u);
    CHECK_FALSE(page.renders.asked.arrangement);
    page.tap(1190, 228); // ARRANGEMENT
    CHECK(page.shows("2 files \xE2\x86\x92 Library / RenderedAudio")); // track 1 is not in the song
    track(3);
    CHECK(asked().tracks == 0b110u);
    CHECK(page.renders.asked.arrangement);
    page.tap(880, 228); // PATTERN: the choices are kept
    CHECK(asked().tracks == 0b011u);
    for (int t = 1; t <= 2; ++t)
        track(t);
    page.tap(1190, 228);
    track(3);
    CHECK(asked().tracks == 0u);
    page.tap(880, 228);
}

// A song does not loop, so there is no start to put its tail on.
TEST_CASE("snapshot.project_renderAudio: an ARRANGEMENT has no WRAP", "[snapshot][song]")
{
    const std::array<gui::screens::ArrangerRow, 2> rows {};
    gui::screens::ArrangerView song;
    song.rows = rows;
    RenderPage page;
    page.fx.base.views["arranger"] = &song;
    auto& values = page.fx.shell->values();
    const auto remainder = [&] { return static_cast<int>(values.get("render.remainder", 0)); };
    constexpr float kMiddle = 1036, kLeft = 880, kRight = 1190; // WRAP; PATTERN and CUT; ARRANGEMENT and LEAVE
    constexpr float kMode = 228, kRemainder = 332;
    page.tap(kMiddle, kRemainder);
    REQUIRE(remainder() == 1); // a PATTERN wraps
    page.tap(kRight, kMode);
    page.tap(kMiddle, kRemainder);
    CHECK(remainder() == 1); // greyed: the choice for a PATTERN is kept
    const auto choices = [&] // the pixels of REMAINDER's three
    {
        const auto img = snapshot::render(page.fx.settle(), 1280, 768);
        const auto row = [&](int y) { return img.px.begin() + y * 1280; };
        return std::vector<std::uint32_t>(row(312), row(352));
    };
    const auto shown = choices();
    page.tap(kRight, kRemainder);
    CHECK(remainder() == 2);
    CHECK(choices() == shown); // LEAVE was shown already, and is chosen now
    page.tap(kLeft, kRemainder);
    CHECK(remainder() == 0);
    page.tap(kMiddle, kRemainder);
    CHECK(remainder() == 0);
    page.push(); // CUT, then LEAVE, then CUT again
    CHECK(remainder() == 2);
    page.push();
    CHECK(remainder() == 0);
    page.tap(kLeft, kMode);
    page.tap(kLeft, kRemainder);
}
