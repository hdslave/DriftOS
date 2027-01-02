// The DECK track's player (engine/sources/DeckSource.h) in the engine: play, pause, seek and TEMPO over a song window
// that the test fills by hand, the pad as PLAY, the ends of a song, a late streamer, two decks and a scene change; and
// what makes it a DJ's player: the hand, CUE and hot cues, SYNC, the key and the XY pad.
#include "base/rt/RealtimeContract.h"
#include "dsp/CueCache.h"
#include "dsp/SongWindow.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/XyFx.h"
#include "engine/sources/DeckSource.h"
#include "engine/sources/SourceBank.h"
#include "model/Enums.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

using engine::Engine;
using engine::kBlockFrames;
using engine::sources::DeckSource;

namespace
{
constexpr double kPi = 3.14159265358979;

// The song and its streamer in one: serve() does what services/decks/DeckStreamer does.
struct Song
{
    Song(std::int64_t length, double songRate, std::function<double(std::int64_t)> wave, int bits = 16,
         std::shared_ptr<dsp::CueCache> cues = {})
        : frames(length), rate(songRate), value(std::move(wave)), window(std::make_shared<dsp::SongWindow>(bits)),
          grid(std::make_shared<dsp::SongGrid>()), cache(std::move(cues)),
          deck(new DeckSource(window, length, songRate, grid, cache))
    {
    }
    ~Song() { deck->release(); }
    Song(const Song&) = delete;
    Song& operator= (const Song&) = delete;

    void serve(std::int64_t upTo = INT64_MAX)
    {
        std::int64_t frame = 0;
        std::uint32_t serial = 0;
        if (window->asked(frame, serial))
        {
            at = std::clamp<std::int64_t>(frame, 0, frames);
            window->restart(at, serial);
            ++restarts;
        }
        while (at < std::min(frames, upTo) && window->ahead() < window->capacity() / 4 * 3)
        {
            const auto n = std::min<std::int64_t>({1024, frames - at, upTo - at});
            std::vector<std::int16_t> piece;
            for (std::int64_t i = 0; i < n; ++i)
            {
                const auto v = static_cast<std::int16_t>(std::lround(value(at + i) * 32767.0));
                piece.push_back(v);
                piece.push_back(v);
            }
            if (! window->append(piece.data(), n))
                break;
            at += n;
        }
        if (at >= frames)
            window->finish();
    }

    // A hot cue with its first quarter of a second kept, as the streamer does.
    void hotCue(int cue, std::int64_t place)
    {
        const auto start = std::max<std::int64_t>(0, place - 8);
        std::vector<std::int16_t> pcm;
        for (int i = 0; i < dsp::CueCache::kSlotFrames; ++i)
            pcm.insert(pcm.end(), 2, static_cast<std::int16_t>(std::lround(value(start + i) * 32767.0)));
        cache->write(cue + 1, start, pcm.data(), dsp::CueCache::kSlotFrames);
        deck->setHotCue(cue, place);
    }

    std::int64_t frames;
    double rate;
    std::function<double(std::int64_t)> value;
    std::shared_ptr<dsp::SongWindow> window;
    std::shared_ptr<dsp::SongGrid> grid;
    std::shared_ptr<dsp::CueCache> cache;
    DeckSource* deck;
    std::int64_t at = 0;
    int restarts = 0;
};

std::function<double(std::int64_t)> tone(double hz, double rate = 44100, double level = 0.5)
{
    return [=](std::int64_t f) { return level * std::sin(2.0 * kPi * hz * static_cast<double>(f) / rate); };
}

// The player alone, block by block, on a thread that may not allocate.
struct Player
{
    explicit Player(Song& s) : song(s) {}
    std::vector<float> run(int blocks, bool serve = true)
    {
        std::vector<float> out;
        for (int b = 0; b < blocks; ++b)
        {
            if (serve)
                song.serve();
            engine::StereoBlock block;
            block.clear();
            bool sounds = false;
            {
                base::rt::ScopedRealtimeThread rt;
                sounds = song.deck->render(ctx, block.l, block.r);
            }
            if (! sounds)
                block.clear();
            out.insert(out.end(), block.l, block.l + kBlockFrames);
            ctx.beats += ctx.bpm * kBlockFrames / (60.0 * ctx.sampleRate);
            if (ctx.playing)
                ctx.ppqStart += ctx.bpm * kBlockFrames / (60.0 * ctx.sampleRate);
        }
        return out;
    }
    void pad(engine::notes::DeckPad what, int value)
    {
        engine::notes::NoteEvent e;
        e.source = engine::notes::NoteSource::Pad;
        e.deck = what;
        (what == engine::notes::DeckPad::Key ? e.semitones : e.pad) = static_cast<std::int8_t>(value);
        song.deck->push(e);
    }
    void hold(int cue, bool down) // a pad in SLICE, pressed and let go
    {
        engine::notes::NoteEvent e;
        e.kind = down ? engine::notes::NoteKind::On : engine::notes::NoteKind::Off;
        e.source = engine::notes::NoteSource::Pad;
        e.deck = engine::notes::DeckPad::HotCue;
        e.pad = static_cast<std::int8_t>(cue);
        e.cueHeld = true;
        song.deck->push(e);
    }
    Song& song;
    engine::BlockContext ctx;
};

float peak(const std::vector<float>& x, std::size_t from = 0)
{
    float p = 0.0f;
    for (auto i = from; i < x.size(); ++i)
        p = std::max(p, std::fabs(x[i]));
    return p;
}

// The largest jump between neighbours: a click.
float worstStep(const std::vector<float>& x)
{
    float w = 0.0f;
    for (std::size_t i = 1; i < x.size(); ++i)
        w = std::max(w, std::fabs(x[i] - x[i - 1]));
    return w;
}

double frequency(const std::vector<float>& x, std::size_t from)
{
    int crossings = 0;
    std::size_t first = 0, last = 0;
    for (auto i = from + 1; i < x.size(); ++i)
        if (x[i - 1] < 0.0f && x[i] >= 0.0f)
        {
            if (crossings++ == 0)
                first = i;
            last = i;
        }
    return crossings < 2 ? 0.0 : (crossings - 1) * 44100.0 / static_cast<double>(last - first);
}
} // namespace

TEST_CASE("deck: it plays the song's own samples at tempo 0, from the start, after a short fade", "[engine][deck]")
{
    Song song(200000, 44100, tone(300));
    Player player(song);
    CHECK(peak(player.run(20)) == 0.0f); // loaded, not started
    CHECK_FALSE(song.deck->state().playing);
    CHECK(song.deck->state().position == 0);

    song.deck->setPlaying(true);
    const auto out = player.run(100);
    CHECK(song.deck->state().playing);
    CHECK_FALSE(song.deck->state().waiting);
    CHECK(song.deck->state().position == 6400);
    bool same = true;
    for (std::size_t i = DeckSource::kFadeFrames; i < out.size(); ++i)
        same = same && std::fabs(out[i] - static_cast<float>(song.value(static_cast<std::int64_t>(i)))) < 1.0e-4f;
    CHECK(same);
    CHECK(std::fabs(out[10]) < std::fabs(static_cast<float>(song.value(10))));
}

TEST_CASE("deck: pause fades out and play goes on from the same place", "[engine][deck]")
{
    Song song(400000, 44100, tone(200));
    Player player(song);
    song.deck->setPlaying(true);
    auto all = player.run(200);
    song.deck->setPlaying(false);
    auto stop = player.run(20);
    CHECK_FALSE(song.deck->state().playing);
    const auto held = song.deck->state().position;
    CHECK(held == 200 * kBlockFrames + DeckSource::kFadeFrames);
    CHECK(peak(stop, DeckSource::kFadeFrames) == 0.0f);
    CHECK(song.deck->state().position == held);
    all.insert(all.end(), stop.begin(), stop.end());
    song.deck->setPlaying(true);
    const auto on = player.run(100);
    CHECK(song.deck->state().position == held + 6400);
    all.insert(all.end(), on.begin(), on.end());
    CHECK(worstStep(all) < 0.02f); // a 200 Hz tone at half scale moves 0.0142 a frame
}

TEST_CASE("deck: TEMPO changes speed and pitch together, up to half and one and a half", "[engine][deck]")
{
    for (const double tempo : {-50.0, -8.0, 4.0, 50.0})
    {
        CAPTURE(tempo);
        Song song(400000, 44100, tone(1000));
        Player player(song);
        song.deck->setTempo(tempo);
        song.deck->setPlaying(true);
        const auto out = player.run(1000);
        CHECK(frequency(out, 1000) == Catch::Approx(1000.0 * (1.0 + tempo / 100.0)).epsilon(0.001));
        CHECK(static_cast<double>(song.deck->state().position) ==
              Catch::Approx(64000.0 * (1.0 + tempo / 100.0)).epsilon(0.001));
        CHECK(peak(out) == Catch::Approx(0.5).margin(0.02));
    }
    // A turn while it plays has no click.
    Song song(400000, 44100, tone(200));
    Player player(song);
    song.deck->setPlaying(true);
    auto out = player.run(100);
    song.deck->setTempo(20.0);
    const auto more = player.run(100);
    out.insert(out.end(), more.begin(), more.end());
    CHECK(worstStep(out) < 0.025f);
}

TEST_CASE("deck: a file of another rate plays at its own pitch", "[engine][deck]")
{
    for (const double rate : {48000.0, 22050.0, 96000.0, 192000.0})
    {
        CAPTURE(rate);
        Song song(600000, rate, tone(1000, rate), 18);
        Player player(song);
        song.deck->setPlaying(true);
        const auto out = player.run(400);
        CHECK(frequency(out, 1000) == Catch::Approx(1000.0).epsilon(0.002));
        CHECK(peak(out) == Catch::Approx(0.5).margin(0.02));
    }
}

TEST_CASE("deck: a seek inside the decoded part is immediate, and has no click", "[engine][deck]")
{
    Song song(400000, 44100, tone(200));
    Player player(song);
    song.deck->setPlaying(true);
    auto out = player.run(100);
    REQUIRE(song.restarts == 1);
    song.deck->seek(20000);
    CHECK(song.deck->state().position == 20000); // at once, before the audio thread took it
    const auto more = player.run(50, false);
    CHECK(song.restarts == 1);
    CHECK(song.deck->state().position == 20000 + 50 * kBlockFrames - DeckSource::kFadeFrames);
    CHECK(peak(more, 2 * DeckSource::kFadeFrames) > 0.45f);
    out.insert(out.end(), more.begin(), more.end());
    CHECK(worstStep(out) < 0.02f);

    song.deck->seek(19000); // a little back
    (void) player.run(20, false);
    CHECK(song.deck->state().position == 19000 + 20 * kBlockFrames - DeckSource::kFadeFrames);
}

TEST_CASE("deck: a seek elsewhere waits, silent, for the song to be decoded there", "[engine][deck]")
{
    Song song(1000000, 44100, tone(200));
    Player player(song);
    song.deck->setPlaying(true);
    (void) player.run(50);
    song.deck->seek(700000);
    const auto dry = player.run(30, false); // the streamer is late
    CHECK(peak(dry, DeckSource::kFadeFrames) == 0.0f);
    CHECK(song.deck->state().playing);
    CHECK(song.deck->state().waiting);
    CHECK(song.deck->state().position == 700000);
    const auto wet = player.run(30);
    CHECK_FALSE(song.deck->state().waiting);
    CHECK(song.deck->state().position == 700000 + 30 * kBlockFrames);
    CHECK(wet.back() == Catch::Approx(song.value(700000 + 30 * kBlockFrames - 1)).margin(1.0e-3));

    // Two seeks before the streamer answers: the last one counts.
    song.deck->seek(100000);
    (void) player.run(10, false);
    song.deck->seek(400000);
    (void) player.run(10, false);
    (void) player.run(10);
    CHECK(song.deck->state().position >= 400000);
    CHECK(song.deck->state().position < 400000 + 10 * kBlockFrames + 1);

    // Paused: the place is kept, and PLAY starts there.
    song.deck->setPlaying(false);
    (void) player.run(10);
    song.deck->seek(12345);
    CHECK(peak(player.run(10)) == 0.0f);
    CHECK(song.deck->state().position == 12345);
    song.deck->setPlaying(true);
    (void) player.run(10);
    CHECK(song.deck->state().position == 12345 + 10 * kBlockFrames);
}

TEST_CASE("deck: when the decoded part runs out it fades, waits and goes on without losing its place", "[engine][deck]")
{
    Song song(400000, 44100, tone(200));
    Player player(song);
    song.serve(30000);
    song.deck->setPlaying(true);
    std::vector<float> out;
    const auto add = [&](const std::vector<float>& x) { out.insert(out.end(), x.begin(), x.end()); };
    add(player.run(600, false));
    const auto at = song.deck->state().position;
    CHECK(song.deck->state().waiting);
    CHECK(song.deck->state().playing);
    CHECK(at > 29000);
    CHECK(at < 30000);
    CHECK(out.back() == 0.0f);
    add(player.run(60));
    CHECK_FALSE(song.deck->state().waiting);
    CHECK(song.deck->state().position == at + 60 * kBlockFrames);
    CHECK(worstStep(out) < 0.02f);
}

TEST_CASE("deck: at the song's end it stops, and PLAY starts it from the top", "[engine][deck]")
{
    Song song(30000, 44100, [](std::int64_t) { return 0.25; });
    Player player(song);
    song.deck->setPlaying(true);
    const auto out = player.run(600);
    CHECK_FALSE(song.deck->state().playing);
    CHECK(song.deck->state().position == 30000);
    CHECK(out[29999] != 0.0f); // the last frame is played
    CHECK(peak(out, 30000) == 0.0f);
    song.deck->setPlaying(true);
    const auto again = player.run(100);
    CHECK(song.deck->state().playing);
    CHECK(song.deck->state().position == 6400);
    CHECK(peak(again) == Catch::Approx(0.25).margin(0.001));

    // A seek to the very end stops there too; a song shorter than the start-up reserve plays.
    song.deck->seek(30000);
    (void) player.run(20);
    CHECK_FALSE(song.deck->state().playing);
    Song tiny(500, 44100, [](std::int64_t) { return 0.25; });
    Player small(tiny);
    tiny.deck->setPlaying(true);
    const auto blip = small.run(20);
    CHECK(peak(blip) > 0.2f);
    CHECK(tiny.deck->state().position == 500);
}

namespace
{
struct Rig
{
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<Song*> songs;

    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    }
    void type(int scene, int track, model::TrackType t)
    {
        e->router().setTrackParam(scene, track, engine::notes::TrackField::Type, static_cast<float>(t));
    }
    std::vector<float> run(int blocks)
    {
        std::vector<float> out, l(kBlockFrames), r(kBlockFrames);
        for (int b = 0; b < blocks; ++b)
        {
            for (auto* s : songs)
                s->serve();
            std::array<float*, Engine::kOutputs> to {};
            to[0] = l.data();
            to[1] = r.data();
            engine::AudioIO io;
            io.out = to.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            out.insert(out.end(), l.begin(), l.end());
        }
        return out;
    }
    void pad(int track, int velocity)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.pad = static_cast<std::int8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = 60;
        REQUIRE(bridge->postNote(n));
    }
    void scene(int s)
    {
        REQUIRE(bridge->post(
            engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(s), 0}));
        for (int k = 0; k < 4 && e->currentScene() != s; ++k)
            run(1);
        REQUIRE(e->currentScene() == s);
    }
};
} // namespace

TEST_CASE("deck: only a full step assigned to a set hot cue launches the song", "[engine][deck][deck-seq]")
{
    Song song(200000, 44100, tone(300), 18); // the cue stays in the decoded window across the loop
    Rig rig;
    rig.songs = {&song};
    rig.type(0, 2, model::TrackType::Deck);
    REQUIRE(song.deck->installInto(*rig.bridge, 0, 2));
    song.deck->setHotCue(15, 12000);
    model::Pattern pattern;
    pattern.cells[2][0].trig = model::Trig::Full; // plain, never PLAY
    pattern.cells[2][1].trig = model::Trig::Full;
    pattern.setLock({1, 2, model::LockSlot::Slice, 0}); // empty cue
    pattern.cells[2][2].trig = model::Trig::Param;
    pattern.setLock({2, 2, model::LockSlot::Slice, 15});
    pattern.cells[2][3].trig = model::Trig::Full;
    pattern.setLock({3, 2, model::LockSlot::Slice, 15});
    REQUIRE(rig.bridge->installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                                    &engine::seq::destroyPattern));
    rig.run(8);
    rig.e->transport().setTempo(120);
    rig.bridge->transport(engine::TransportCmd::Play);
    constexpr int kOnset = 16537; // floor(3 sixteenths at 120 BPM and 44100 Hz)
    rig.run(kOnset / kBlockFrames);
    CHECK_FALSE(song.deck->state().playing);
    rig.run(1);
    REQUIRE(song.deck->state().playing);
    CHECK(song.deck->state().position == 12000 + kBlockFrames - kOnset % kBlockFrames);
    // Loop to the same cue. The usual fade out precedes the jump while playing.
    constexpr int kNext = kOnset + 88200;
    constexpr int kBlocks = kNext / kBlockFrames + DeckSource::kFadeFrames / kBlockFrames + 1;
    CHECK(peak(rig.run(kBlocks - (kOnset / kBlockFrames + 1))) > 0.1f);
    CHECK(song.deck->state().playing);
    CHECK(song.deck->state().position == 12000 + kBlocks * kBlockFrames - kNext - DeckSource::kFadeFrames);
    DeckSource::Mark mark;
    CHECK_FALSE(song.deck->nextMark(mark));
}

TEST_CASE("deck: STOP stops a song as it does the rest, and only a sequenced cue or a hand starts it again",
          "[engine][deck][deck-stop]")
{
    using engine::TransportCmd;
    Song song(2000000, 44100, tone(300), 19);
    Rig rig;
    rig.songs = {&song};
    rig.type(0, 2, model::TrackType::Deck);
    REQUIRE(song.deck->installInto(*rig.bridge, 0, 2));
    auto& d = *song.deck;
    const auto playing = [&] { return d.state().playing; };
    const auto stop = [&] {
        rig.bridge->transport(TransportCmd::Stop, 1.0);
        const auto out = rig.run(8);
        CHECK(worstStep(out) < 0.05f); // a fade
        return out;
    };
    d.setPlaying(true);
    rig.run(50);
    // With the sequencer at a stand: STOP is still STOP.
    stop();
    CHECK_FALSE(playing());
    const auto place = d.state().position;
    CHECK(peak(rig.run(50)) == 0.0f);
    CHECK(d.state().position == place);

    // PLAY leaves it alone, and so does the pause of the PLAY key.
    rig.bridge->transport(TransportCmd::Play);
    CHECK(peak(rig.run(50)) == 0.0f);
    CHECK_FALSE(playing());
    d.setPlaying(true);
    rig.run(20);
    rig.bridge->transport(TransportCmd::Pause, 1.0);
    rig.run(20);
    CHECK(playing());
    rig.bridge->transport(TransportCmd::Continue);
    rig.run(20);
    stop();
    CHECK_FALSE(playing());

    // A cue in the pattern starts it, in every run. (Not the block of STOP: that comes first.)
    d.setHotCue(4, 100000);
    model::Pattern pattern;
    pattern.cells[2][1].trig = model::Trig::Full;
    pattern.setLock({1, 2, model::LockSlot::Slice, 4});
    REQUIRE(rig.bridge->installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                                    &engine::seq::destroyPattern));
    rig.run(4);
    for (int k = 0; k < 2; ++k)
    {
        rig.bridge->transport(TransportCmd::Play);
        rig.run(20);
        CHECK_FALSE(playing());
        rig.run(200);
        CHECK(playing());
        CHECK(d.state().position > 100000);
        stop();
        CHECK_FALSE(playing());
    }

    // SLIP's song stops too, and a loop stays set. A finger on the song has lost it.
    song.grid->publish({22050, 0});
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    rig.run(400);
    d.loop(base::LoopAction::Auto, 8);
    rig.run(400);
    REQUIRE(d.state().loop.returning >= 0);
    stop();
    CHECK_FALSE(playing());
    CHECK(d.state().loop.active);
    CHECK(d.state().loop.returning == -1);
    d.setPlaying(true);
    rig.run(20);
    d.grab(true);
    rig.run(20);
    stop();
    rig.run(20);
    CHECK_FALSE(playing());
    CHECK_FALSE(d.state().held);
    d.grab(false);
    CHECK(peak(rig.run(20)) == 0.0f);

    // Told not to follow, it plays over every STOP.
    d.setFollowStop(false);
    d.setPlaying(true);
    rig.run(20);
    stop();
    stop();
    CHECK(playing());
    CHECK(peak(rig.run(20)) > 0.4f);
}

TEST_CASE("deck: two recorded cue notes on one step jump in time order", "[engine][deck][deck-seq]")
{
    Song song(200000, 44100, tone(300), 18);
    Rig rig;
    rig.songs = {&song};
    rig.type(0, 2, model::TrackType::Deck);
    REQUIRE(song.deck->installInto(*rig.bridge, 0, 2));
    song.deck->setHotCue(0, 9000);
    song.deck->setHotCue(15, 16000);
    model::Pattern pattern;
    pattern.cells[2][0].trig = model::Trig::Full;
    pattern.setLock({0, 2, model::LockSlot::MidiNote, 36});
    pattern.setLock({0, 2, model::LockSlot::Note2, 15});
    pattern.setLock({0, 2, model::LockSlot::NoteDelay1, 0.25});
    REQUIRE(rig.bridge->installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                                    &engine::seq::destroyPattern));
    rig.run(8);
    rig.e->transport().setTempo(120);
    rig.bridge->transport(engine::TransportCmd::Play);
    rig.run(1);
    REQUIRE(song.deck->state().playing);
    CHECK(song.deck->state().position == 16000 + kBlockFrames);
    constexpr int kLater = 1378; // quarter of a sixteenth at 120 BPM
    constexpr int kBlocks = (kLater + DeckSource::kFadeFrames) / kBlockFrames + 2;
    rig.run(kBlocks - 1);
    CHECK(song.deck->state().position == 9000 + kBlocks * kBlockFrames - kLater - DeckSource::kFadeFrames);
}

TEST_CASE("deck: MIDI recalls the mapped cue at its frame and does not set empty cues", "[engine][deck][deck-seq]")
{
    Song song(200000, 44100, tone(300));
    Rig rig;
    rig.songs = {&song};
    rig.type(0, 2, model::TrackType::Deck);
    REQUIRE(song.deck->installInto(*rig.bridge, 0, 2));
    song.deck->setHotCue(0, 9000);
    rig.run(8);
    const auto send = [&](int channel, int key, int velocity) {
        engine::midi_rt::MidiInEvent msg;
        msg.size = 3;
        msg.bytes[0] = static_cast<std::uint8_t>(0x90 | channel);
        msg.bytes[1] = static_cast<std::uint8_t>(key);
        msg.bytes[2] = static_cast<std::uint8_t>(velocity);
        rig.e->midi().injectAt(msg, static_cast<double>(rig.e->blocks() * kBlockFrames + 23));
        rig.run(1);
    };
    send(1, 36, 100); // wrong channel
    send(2, 35, 100);
    send(2, 52, 100);
    send(2, 51, 100); // unset
    send(2, 36, 0);
    CHECK_FALSE(song.deck->state().playing);
    send(2, 36, 100);
    REQUIRE(song.deck->state().playing);
    CHECK(song.deck->state().position == 9000 + kBlockFrames - 23);
    send(2, 36, 0);
    send(2, 51, 100);
    REQUIRE(song.deck->state().playing);
    CHECK(song.deck->state().position == 9000 + 3 * kBlockFrames - 23);
    song.deck->setHotCue(15, 16000);
    rig.run(6);
    send(2, 51, 100);
    rig.run(6);
    CHECK(song.deck->state().playing);
    CHECK(song.deck->state().position == 16000 + 7 * kBlockFrames - 23 - DeckSource::kFadeFrames);
    DeckSource::Mark mark;
    CHECK_FALSE(song.deck->nextMark(mark));
}

TEST_CASE("deck: two decks play on their tracks; the pad plays and pauses", "[engine][deck]")
{
    Song a(400000, 44100, tone(300)), b(400000, 48000, tone(500, 48000));
    {
        Rig rig;
        rig.songs = {&a, &b};
        rig.type(0, 2, model::TrackType::Deck);
        rig.type(0, 9, model::TrackType::Deck);
        REQUIRE(a.deck->installInto(*rig.bridge, 0, 2));
        REQUIRE(b.deck->installInto(*rig.bridge, 0, 9));
        rig.run(20);
        rig.pad(2, 100);
        rig.run(4);
        CHECK(a.deck->state().playing);
        CHECK_FALSE(b.deck->state().playing);
        rig.pad(2, 0); // the lift changes nothing
        const auto one = rig.run(100);
        CHECK(a.deck->state().playing);
        CHECK(frequency(one, 1000) == Catch::Approx(300.0).epsilon(0.01));
        rig.pad(9, 100);
        const auto two = rig.run(100);
        CHECK(b.deck->state().playing);
        CHECK(peak(two, 3000) > 1.3f * peak(one, 3000));
        rig.pad(2, 100);
        const auto left = rig.run(100);
        CHECK_FALSE(a.deck->state().playing);
        CHECK(frequency(left, 3000) == Catch::Approx(500.0).epsilon(0.01));

        // Another type: it pauses, and nothing sounds after the fade.
        rig.type(0, 9, model::TrackType::Sample);
        const auto gone = rig.run(100);
        CHECK_FALSE(b.deck->state().playing);
        CHECK(peak(gone, 3000) < 1.0e-4f);
    }
}

TEST_CASE("deck: a song goes on over a change to a scene that has it on the same track, else it pauses",
          "[engine][deck][scene]")
{
    Song a(800000, 44100, tone(300));
    {
        Rig rig;
        rig.songs = {&a};
        for (const int s : {0, 1})
        {
            rig.type(s, 4, model::TrackType::Deck);
            REQUIRE(a.deck->installInto(*rig.bridge, s, 4));
        }
        rig.run(10);
        a.deck->setPlaying(true);
        rig.run(100);
        const auto before = a.deck->state().position;
        rig.scene(1);
        const auto over = rig.run(100);
        CHECK(a.deck->state().playing);
        CHECK(a.deck->state().position > before + 90 * kBlockFrames);
        CHECK(peak(over) > 0.1f);
        rig.scene(2);
        rig.run(20);
        CHECK_FALSE(a.deck->state().playing);
        const auto held = a.deck->state().position;
        rig.run(20);
        CHECK(a.deck->state().position == held);
        rig.scene(0);
        rig.run(20);
        CHECK_FALSE(a.deck->state().playing); // it waits for PLAY
        CHECK(a.deck->state().position == held);
    }
}

namespace
{
using engine::notes::DeckPad;

// How far the song is from DriftOS's beats, in beats.
double off(const Player& p, const dsp::BeatGrid& g, double masterBeats)
{
    const double d = g.beatsAt(static_cast<double>(p.song.deck->state().position)) - masterBeats;
    return d - std::round(d);
}
} // namespace

TEST_CASE("deck: a hand holds, scratches and lets go", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, tone(200), 18);
    Player player(song);
    auto& deck = *song.deck;
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(1500); // 2.2 s
    const auto before = deck.state().position;

    // Held: the song stands still within a moment, and is silent.
    deck.grab(true);
    (void) player.run(150);
    CHECK(deck.state().held);
    CHECK(deck.state().playing);
    const auto still = deck.state().position;
    CHECK(std::abs(still - before) < 1500);
    CHECK(peak(player.run(50)) < 1.0e-3f);

    // It follows the finger to the frame, forwards and back past the grab; what is heard is the song at that speed.
    const auto held = deck.state().position;
    std::vector<float> out;
    for (int i = 1; i <= 200; ++i) // forwards, twice as fast as it plays
    {
        deck.drag(i * 2.0 * kBlockFrames);
        const auto one = player.run(1);
        out.insert(out.end(), one.begin(), one.end());
    }
    CHECK(frequency(out, 6400) == Catch::Approx(400.0).epsilon(0.02));
    (void) player.run(200);
    CHECK(std::abs(deck.state().position - held - 25600) < 1600); // (the grab's own few frames)
    out.clear();
    for (int i = 1; i <= 300; ++i)
    {
        deck.drag(25600 - i * 2.0 * kBlockFrames);
        const auto one = player.run(1);
        out.insert(out.end(), one.begin(), one.end());
    }
    CHECK(frequency(out, 6400) == Catch::Approx(400.0).epsilon(0.02)); // backwards
    (void) player.run(200);
    CHECK(std::abs(deck.state().position - held + 12800) < 1600);
    CHECK(song.restarts == 1); // nothing had to be decoded again

    // Let go: it plays on from there, at its own speed.
    deck.grab(false);
    (void) player.run(300);
    CHECK_FALSE(deck.state().held);
    const auto from = deck.state().position;
    const auto on = player.run(100);
    CHECK(deck.state().position == from + 6400);
    CHECK(frequency(on, 0) == Catch::Approx(200.0).epsilon(0.01));

    // Paused, it can be moved too, and stays where it is left.
    deck.setPlaying(false);
    (void) player.run(20);
    deck.grab(true);
    deck.drag(5000);
    CHECK(peak(player.run(60)) > 0.2f);
    (void) player.run(200);
    deck.grab(false);
    (void) player.run(100);
    CHECK_FALSE(deck.state().held);
    const auto left = deck.state().position;
    CHECK(peak(player.run(50)) == 0.0f);
    CHECK(deck.state().position == left);

    // Not before the start; far back, where nothing is decoded any more, it waits for that and goes on.
    deck.grab(true);
    deck.drag(-9.0e6);
    (void) player.run(400);
    CHECK(deck.state().position == 0);
    deck.grab(false);
    (void) player.run(100);
    Song small(400000, 44100, tone(200), 14); // a ring of 16,384 frames
    Player other(small);
    small.deck->seek(200000);
    (void) other.run(20);
    small.deck->grab(true);
    small.deck->drag(-50000);
    (void) other.run(3000);
    CHECK(std::abs(small.deck->state().position - 150000) < 100);
    CHECK(small.restarts > 1);
}

TEST_CASE("deck: NUDGE bends the speed while the finger moves, and never stops the song", "[engine][deck][nudge]")
{
    Song song(2000000, 44100, tone(200), 18);
    Player player(song);
    auto& deck = *song.deck;
    deck.setNudge(true);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(300);
    // A finger that moves `speed` times as fast as the song plays, for `blocks`; how far that took the song.
    const auto drag = [&](double speed, int blocks, std::vector<float>& out) {
        const auto from = deck.state().position;
        deck.grab(true);
        for (int i = 1; i <= blocks; ++i)
        {
            deck.drag(i * speed * kBlockFrames);
            const auto one = player.run(1);
            out.insert(out.end(), one.begin(), one.end());
            CHECK_FALSE(deck.state().held); // no hand
        }
        return static_cast<double>(deck.state().position - from);
    };
    const auto settle = [&] {
        deck.grab(false);
        (void) player.run(300);
        CHECK(deck.state().bend == 0.0);
        const auto from = deck.state().position;
        const auto on = player.run(100);
        CHECK(deck.state().position == from + 6400); // its own speed again
        CHECK(frequency(on, 0) == Catch::Approx(200.0).epsilon(0.01));
    };
    for (const double way : {1.0, -1.0})
    {
        CAPTURE(way);
        std::vector<float> out;
        const double gone = drag(way, 700, out); // a second
        CHECK(deck.state().bend == Catch::Approx(way / 16).epsilon(0.01));
        CHECK(deck.state().speed == 1.0); // what the page calls TEMPO and BPM stays
        CHECK(gone == Catch::Approx(700.0 * kBlockFrames * (1.0 + way / 16)).epsilon(0.005));
        CHECK(frequency(out, 12000) == Catch::Approx(200.0 * (1.0 + way / 16)).epsilon(0.005));
        CHECK(worstStep(out) < 0.02f); // no click
        settle();
        out.clear();
        (void) drag(way * 9.0, 200, out); // as far as it goes
        CHECK(deck.state().bend == Catch::Approx(way * DeckSource::kMostBend));
        CHECK(worstStep(out) < 0.02f);
        settle();
    }

    // A finger that rests bends nothing, and a whole drag leaves the song a sixteenth of it further.
    std::vector<float> out;
    const auto from = deck.state().position;
    deck.grab(true);
    deck.drag(1600);
    (void) player.run(700);
    CHECK(static_cast<double>(deck.state().position - from) == Catch::Approx(700.0 * kBlockFrames + 100).margin(3));
    CHECK(std::abs(deck.state().bend) < 1.0e-4);

    // PAUSE under the finger pauses.
    deck.setPlaying(false);
    (void) player.run(20);
    deck.drag(-4000);
    CHECK(peak(player.run(50)) == 0.0f);
    deck.grab(false);

    // The song's end is met at any speed.
    deck.seek(1900000);
    deck.setPlaying(true);
    (void) player.run(100);
    deck.grab(true);
    for (int i = 1; i <= 2500 && deck.state().playing; ++i)
    {
        deck.drag(i * 9.0 * kBlockFrames);
        (void) player.run(1);
    }
    CHECK_FALSE(deck.state().playing);
}

TEST_CASE("deck: NUDGE places a paused song, finer than a hand, and PLAY goes on from there", "[engine][deck][nudge]")
{
    Song song(2000000, 44100, tone(200), 18);
    Player player(song);
    auto& deck = *song.deck;
    deck.setNudge(true);
    (void) player.run(10);
    deck.seek(100000);
    (void) player.run(10);
    deck.grab(true);
    deck.drag(8000);
    CHECK(peak(player.run(40)) > 0.1f); // it is heard
    (void) player.run(300);
    CHECK(deck.state().held);
    CHECK(std::abs(deck.state().position - 102000) < 20);

    deck.setPlaying(true); // the finger stays down: it bends from now on
    (void) player.run(300);
    CHECK_FALSE(deck.state().held);
    CHECK(std::abs(deck.state().position - 102000 - 300 * kBlockFrames) < 200);
    CHECK(deck.state().bend == 0.0);
    for (int i = 1; i <= 300; ++i)
    {
        deck.drag(8000 + i * kBlockFrames);
        (void) player.run(1);
    }
    CHECK(deck.state().bend == Catch::Approx(1.0 / 16).epsilon(0.02));
    deck.grab(false);

    // What the finger does is settled when it comes down.
    deck.setNudge(false);
    (void) player.run(300);
    deck.grab(true);
    deck.setNudge(true);
    (void) player.run(150);
    CHECK(deck.state().held);
}

TEST_CASE("deck: a seek or a cue takes the song out of the hand", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, tone(200));
    Player player(song);
    (void) player.run(10);
    song.deck->setPlaying(true);
    (void) player.run(500);
    song.deck->grab(true);
    (void) player.run(100);
    song.deck->seek(300000);
    (void) player.run(60);
    CHECK_FALSE(song.deck->state().held);
    CHECK(song.deck->state().position > 300000);
    song.deck->drag(-20000); // the finger is still down
    const auto from = song.deck->state().position;
    (void) player.run(100);
    CHECK(song.deck->state().position == from + 6400);
}

TEST_CASE("deck: CUE sets its point, returns to it, and plays while it is held", "[engine][deck][cue]")
{
    Song song(2000000, 44100, tone(200));
    Player player(song);
    auto& deck = *song.deck;
    DeckSource::Mark mark;
    (void) player.run(10);
    deck.seek(50000);
    (void) player.run(20);

    deck.cue(true); // paused elsewhere: here
    (void) player.run(4);
    deck.cue(false);
    (void) player.run(4);
    CHECK(deck.state().cue == 50000);
    REQUIRE(deck.nextMark(mark));
    CHECK(mark.hotCue == -1);
    CHECK(mark.frame == 50000);
    CHECK_FALSE(deck.nextMark(mark));
    CHECK_FALSE(deck.state().playing);

    deck.cue(true); // on it: plays while held
    (void) player.run(100);
    CHECK(deck.state().playing);
    CHECK(deck.state().cueing);
    CHECK(deck.state().position > 55000);
    deck.cue(false);
    (void) player.run(20);
    CHECK_FALSE(deck.state().playing);
    CHECK(deck.state().position == 50000);

    deck.cue(true);
    (void) player.run(50);
    deck.setPlaying(true); // PLAY meanwhile: it goes on
    (void) player.run(4);
    deck.cue(false);
    (void) player.run(100);
    CHECK(deck.state().playing);
    CHECK_FALSE(deck.state().cueing);

    deck.cue(true); // playing: back, paused
    (void) player.run(20);
    CHECK_FALSE(deck.state().playing);
    CHECK(deck.state().position == 50000);
    deck.cue(false);
    (void) player.run(20);
    CHECK(deck.state().position == 50000);
    CHECK(deck.state().cue == 50000);
    CHECK_FALSE(deck.nextMark(mark));
}

TEST_CASE("deck: SLICE pads set, play and clear hot cues, on the beat with QUANTIZE", "[engine][deck][cue]")
{
    Song song(2000000, 44100, tone(200));
    Player player(song);
    auto& deck = *song.deck;
    DeckSource::Mark mark;
    (void) player.run(10);
    deck.seek(80000);
    (void) player.run(20);
    player.pad(DeckPad::HotCue, 3);
    (void) player.run(2);
    REQUIRE(deck.nextMark(mark));
    CHECK(mark.hotCue == 3);
    CHECK(mark.frame == 80000);
    CHECK_FALSE(deck.state().playing);

    deck.seek(200000);
    (void) player.run(20);
    player.pad(DeckPad::HotCue, 3); // it plays from there at once
    (void) player.run(50);
    CHECK(deck.state().playing);
    CHECK(deck.state().position > 80000);
    CHECK(deck.state().position < 84000);
    CHECK_FALSE(deck.nextMark(mark));

    // Beats of 22,050 frames from 1,000 on: the next one lands on one.
    song.grid->publish({22050, 1000});
    deck.setHotCue(5, 123456); // the project's own
    deck.seek(1000 + 4 * 22050 + 700);
    deck.setPlaying(false);
    (void) player.run(20);
    player.pad(DeckPad::HotCue, 0);
    (void) player.run(2);
    REQUIRE(deck.nextMark(mark));
    CHECK(mark.frame == 1000 + 4 * 22050);
    deck.setQuantize(false);
    player.pad(DeckPad::HotCue, 1);
    (void) player.run(2);
    REQUIRE(deck.nextMark(mark));
    CHECK(mark.frame == 1000 + 4 * 22050 + 700);

    player.pad(DeckPad::ClearHotCue, 5);
    player.pad(DeckPad::ClearHotCue, 9); // an empty one
    (void) player.run(2);
    REQUIRE(deck.nextMark(mark));
    CHECK(mark.hotCue == 5);
    CHECK(mark.frame == DeckSource::kNoCue);
    CHECK_FALSE(deck.nextMark(mark));
}

TEST_CASE("deck: SYNC takes DriftOS's tempo and beats", "[engine][deck][sync]")
{
    Song song(6000000, 44100, tone(200));
    const dsp::BeatGrid grid {44100 * 60.0 / 120.0, 5000}; // 120 BPM
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.bpm = 128;
    player.ctx.playing = true;
    player.ctx.ppqStart = 17.3;
    deck.setSync(true);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(200);
    CHECK(deck.state().speed == Catch::Approx(1.0)); // its beats are not known yet

    song.grid->publish(grid);
    (void) player.run(300);
    CHECK(deck.state().speed == Catch::Approx(128.0 / 120.0).epsilon(0.002));
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    const auto from = deck.state().position;
    (void) player.run(2000);
    CHECK(static_cast<double>(deck.state().position - from) == Catch::Approx(128000.0 * 128 / 120).epsilon(0.001));
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.002);

    // TEMPO is not heard meanwhile; another tempo, a locate, a jump and a scratch are met again.
    deck.setTempo(20);
    player.ctx.bpm = 110;
    (void) player.run(1000);
    CHECK(deck.state().speed == Catch::Approx(110.0 / 120.0).epsilon(0.002));
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    player.ctx.ppqStart += 0.37;
    (void) player.run(60);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    deck.seek(1234567);
    (void) player.run(60);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    CHECK(std::abs(deck.state().position - 1234567) < 15000 + 60 * kBlockFrames);
    deck.grab(true);
    deck.drag(-7000);
    (void) player.run(100);
    deck.grab(false);
    (void) player.run(400);
    CHECK_FALSE(deck.state().held);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);

    // Half and twice the tempo.
    player.ctx.bpm = 230;
    (void) player.run(1000);
    CHECK(deck.state().speed == Catch::Approx(115.0 / 120.0).epsilon(0.002));
    player.ctx.bpm = 62;
    (void) player.run(4000);
    CHECK(deck.state().speed == Catch::Approx(124.0 / 120.0).epsilon(0.002));

    // The transport stands still: the engine's own beat, which a second deck shares.
    player.ctx.bpm = 120;
    player.ctx.playing = false;
    (void) player.run(1000);
    CHECK(std::abs(off(player, grid, player.ctx.beats)) < 0.005);

    deck.setSync(false);
    (void) player.run(200);
    CHECK(deck.state().speed == Catch::Approx(1.2).epsilon(0.001));
}

TEST_CASE("deck: a nudge moves a synced song off the beat and leaves it there", "[engine][deck][sync][nudge]")
{
    Song song(6000000, 44100, tone(200));
    const dsp::BeatGrid grid {44100 * 60.0 / 120.0, 5000};
    song.grid->publish(grid);
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.bpm = 124;
    player.ctx.playing = true;
    deck.setSync(true);
    deck.setNudge(true);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(1500);
    const auto offNow = [&] { return off(player, grid, player.ctx.ppqStart); };
    REQUIRE(std::abs(offNow()) < 0.003);

    const auto nudge = [&](double frames) {
        deck.grab(true);
        for (int i = 1; i <= 600; ++i) // slowly enough to bend by less than it may
        {
            deck.drag(frames * i / 600);
            (void) player.run(1);
        }
        (void) player.run(300);
        deck.grab(false);
        (void) player.run(3000); // it is not pulled back
    };
    const double beat = grid.beat;
    nudge(0.04 * beat * 16);
    CHECK(offNow() == Catch::Approx(0.04).margin(0.004));
    CHECK(deck.state().speed == Catch::Approx(124.0 / 120.0).epsilon(0.001)); // the tempo stays DriftOS's
    nudge(-0.2 * beat * 16); // further than SYNC lets anything else be off
    CHECK(offNow() == Catch::Approx(-0.16).margin(0.006));

    // SYNC again, a jump and a start are on the beat.
    SECTION("SYNC off and on")
    {
        deck.setSync(false);
        (void) player.run(4);
        deck.setSync(true);
    }
    SECTION("SYNC off and on, a little beside it")
    {
        nudge(0.1 * beat * 16);
        CHECK(offNow() == Catch::Approx(-0.06).margin(0.006));
        deck.setSync(false);
        (void) player.run(4);
        deck.setSync(true);
        (void) player.run(60); // at once
        CHECK(std::abs(offNow()) < 0.004);
    }
    SECTION("a jump") { deck.seek(2000000); }
    SECTION("a start")
    {
        deck.setPlaying(false);
        (void) player.run(40);
        deck.setPlaying(true);
    }
    (void) player.run(1500);
    CHECK(std::abs(offNow()) < 0.004);
}

TEST_CASE("deck: SCALE pads move the pitch and leave the tempo", "[engine][deck][key]")
{
    Song song(4000000, 44100, tone(300));
    Player player(song);
    auto& deck = *song.deck;
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(200);
    for (const int key : {12, 7, -5, -12})
    {
        CAPTURE(key);
        player.pad(DeckPad::Key, key);
        (void) player.run(60);
        const auto from = deck.state().position;
        const auto out = player.run(400);
        CHECK(deck.state().key == key);
        CHECK(deck.state().position == from + 25600);
        CHECK(frequency(out, 0) == Catch::Approx(300.0 * std::exp2(key / 12.0)).epsilon(0.015));
        CHECK(peak(out) > 0.4f);
        CHECK(peak(out) < 0.65f);
    }
    player.pad(DeckPad::Key, 14); // one octave of it is out of reach: the same note below
    (void) player.run(4);
    CHECK(deck.state().key == 2);

    // Back at 0 it is the song itself again, to the sample.
    player.pad(DeckPad::Key, 0);
    (void) player.run(60);
    const auto from = deck.state().position;
    const auto out = player.run(4);
    for (std::size_t i = 0; i < out.size(); i += 17)
        REQUIRE(out[i] == Catch::Approx(song.value(from + static_cast<std::int64_t>(i))).margin(1.0e-4));
    // A jump and TEMPO with the key moved.
    player.pad(DeckPad::Key, 5);
    deck.setTempo(10);
    deck.seek(1000000);
    (void) player.run(100);
    const auto fast = player.run(400);
    CHECK(frequency(fast, 0) == Catch::Approx(330.0 * std::exp2(5 / 12.0)).epsilon(0.015));
}

TEST_CASE("deck: with the key moved the song stays at its playhead when the speed changes", "[engine][deck][key]")
{
    // A hit every half second: each has to sound when the playhead passes it.
    constexpr std::int64_t kEvery = 22050;
    Song song(4000000, 44100, [](std::int64_t f) {
        const auto t = static_cast<double>(f % kEvery);
        return 0.02 * std::sin(0.03 * static_cast<double>(f)) + 0.8 * std::exp(-t / 300.0) * std::cos(0.5 * t);
    });
    Player player(song);
    auto& deck = *song.deck;
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(20);
    for (const int key : {5, -7})
    {
        player.pad(DeckPad::Key, key);
        double tempo = 0;
        for (const double percent : {0.0, 10.0, -10.0, 10.0, -10.0, 0.0})
        {
            CAPTURE(key, percent);
            for (; tempo != percent; tempo += tempo < percent ? 0.5 : -0.5) // turned, not switched
            {
                deck.setTempo(tempo);
                (void) player.run(3);
            }
            deck.setTempo(percent);
            (void) player.run(500);
            int hits = 0;
            std::int64_t quiet = 0;
            for (int block = 0; block < 1400; ++block)
            {
                const auto from = deck.state().position;
                const auto out = player.run(1);
                const auto passed = static_cast<double>(deck.state().position - from) / kBlockFrames;
                for (std::size_t i = 0; i < out.size(); ++i, ++quiet)
                    if (std::abs(out[i]) > 0.3f)
                    {
                        const double place = static_cast<double>(from) + passed * static_cast<double>(i);
                        if (quiet > 9000)
                        {
                            ++hits;
                            CHECK(std::abs(std::remainder(place, static_cast<double>(kEvery))) < 44.0); // a millisecond
                        }
                        quiet = 0;
                    }
            }
            CHECK(hits >= 3);
        }
    }
}

TEST_CASE("deck: XY uses the master pad's Velvet response and releases to dry", "[engine][deck][xyfx]")
{
    using engine::fxbank::XyField;
    Song song(200000, 44100, tone(1000));
    Player player(song);
    song.deck->setPlaying(true);
    (void) player.run(100);
    const float dry = peak(player.run(20));
    REQUIRE(dry > 0.4f);
    REQUIRE(song.deck->pad(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("FILTER"))));
    song.deck->pad(XyField::Mix, 100);
    song.deck->pad(XyField::X, static_cast<float>(std::log(50.0) / std::log(1000.0)));
    song.deck->pad(XyField::Y, 1.0f);
    song.deck->pad(XyField::Touch, 1);
    for (int slope : {0, 1})
    {
        song.deck->pad(XyField::Option, static_cast<float>(slope), 1);
        (void) player.run(100);
        REQUIRE(song.deck->state().padActive);
        CHECK(peak(player.run(20)) / dry == Catch::Approx(slope == 0 ? 1.02862 : 0.97076).margin(0.003));
    }
    song.deck->pad(XyField::Touch, 0);
    (void) player.run(200);
    CHECK_FALSE(song.deck->state().padActive);
    CHECK(peak(player.run(20)) == Catch::Approx(dry).margin(0.001));
}

TEST_CASE("deck: its XY pad plays the song only while it is touched", "[engine][deck][xy]")
{
    using engine::fxbank::XyField;
    Song song(4000000, 44100, tone(300)), twin(4000000, 44100, tone(300));
    Player player(song), dry(twin);
    for (auto* p : {&player, &dry})
    {
        (void) p->run(10);
        p->song.deck->setPlaying(true);
        (void) p->run(100);
    }
    REQUIRE(song.deck->pad(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("DISTORTION"))));
    REQUIRE(song.deck->pad(XyField::Mix, 100));
    CHECK(player.run(100) == dry.run(100)); // untouched: the song, bit for bit
    song.deck->pad(XyField::X, 0.9f);
    song.deck->pad(XyField::Y, 0.8f);
    song.deck->pad(XyField::Touch, 1);
    const auto wet = player.run(100), plain = dry.run(100);
    CHECK(song.deck->state().padActive);
    CHECK(song.deck->state().padX == Catch::Approx(0.9f));
    double apart = 0;
    for (std::size_t i = 3000; i < wet.size(); ++i)
        apart = std::max(apart, std::abs(static_cast<double>(wet[i] - plain[i])));
    CHECK(apart > 0.05);
    song.deck->pad(XyField::Touch, 0);
    (void) player.run(200);
    (void) dry.run(200);
    CHECK_FALSE(song.deck->state().padActive);
    CHECK(player.run(50) == dry.run(50));

    // An echo goes on after a pause; a scene change ends it.
    song.deck->pad(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("ECHO OUT")));
    song.deck->pad(XyField::Hold, 1);
    song.deck->pad(XyField::X, 0.5f);
    song.deck->pad(XyField::Y, 0.9f);
    song.deck->pad(XyField::Touch, 1);
    (void) player.run(400);
    song.deck->pad(XyField::Touch, 0);
    song.deck->setPlaying(false);
    (void) player.run(20);
    CHECK(peak(player.run(700)) > 0.01f);
    CHECK(song.deck->sounding());
    song.deck->allNotesOff(0);
    (void) player.run(100);
    CHECK_FALSE(song.deck->sounding());
}

TEST_CASE("deck: SLICE and SCALE pads reach the selected DECK track through the router", "[engine][deck][cue][key]")
{
    Song a(800000, 44100, tone(300));
    {
        Rig rig;
        rig.songs = {&a};
        rig.type(0, 4, model::TrackType::Deck);
        REQUIRE(a.deck->installInto(*rig.bridge, 0, 4));
        rig.run(10);
        auto& router = rig.e->router();
        router.setSelected(4);
        router.setPadMode(engine::notes::PadMode::Slice);
        a.deck->seek(30000);
        rig.run(20);
        rig.pad(6, 100);
        rig.pad(6, 0);
        rig.run(4);
        DeckSource::Mark mark;
        REQUIRE(a.deck->nextMark(mark));
        CHECK(mark.hotCue == 6);
        CHECK(mark.frame == 30000);
        CHECK_FALSE(a.deck->state().playing);
        router.setPadMode(engine::notes::PadMode::Slice, false, true); // a step is held
        rig.pad(6, 100);
        rig.pad(7, 100);
        rig.run(4);
        CHECK_FALSE(a.deck->state().playing);
        CHECK_FALSE(a.deck->nextMark(mark));
        router.setPadMode(engine::notes::PadMode::Slice);
        rig.pad(6, 100);
        rig.run(10);
        CHECK(a.deck->state().playing);

        router.setShift(true);
        rig.pad(6, 100);
        rig.run(4);
        REQUIRE(a.deck->nextMark(mark));
        CHECK(mark.frame == DeckSource::kNoCue);
        CHECK(a.deck->state().playing);

        // In the other modes SHIFT + pad pauses, as it does a track of any kind; a choke group is not for songs.
        router.setPadMode(engine::notes::PadMode::Play);
        rig.pad(4, 100);
        rig.pad(4, 0);
        rig.run(20);
        CHECK_FALSE(a.deck->state().playing);
        a.deck->setPlaying(true);
        router.setShift(false);
        router.setChoke(0, 4, 3);
        router.setChoke(0, 5, 3);
        rig.pad(5, 100);
        rig.pad(5, 0);
        rig.run(20);
        CHECK(a.deck->state().playing);

        router.setPadMode(engine::notes::PadMode::Scale);
        rig.pad(3, 100);
        rig.run(4);
        CHECK(a.deck->state().playing);
        const int three = a.deck->state().key;
        rig.pad(5, 100);
        rig.run(4);
        CHECK(a.deck->state().key != three);
    }
}

// ---- what several of these do at the same time ----

namespace
{
// A decoder that takes its time: so many frames a block.
std::vector<float> slowly(Player& p, int blocks, std::int64_t perBlock)
{
    std::vector<float> out;
    for (int b = 0; b < blocks; ++b)
    {
        std::int64_t frame = 0;
        std::uint32_t serial = 0;
        if (p.song.window->asked(frame, serial))
            p.song.at = frame; // serve() starts there
        p.song.serve(p.song.at + perBlock);
        const auto one = p.run(1, false);
        out.insert(out.end(), one.begin(), one.end());
    }
    return out;
}

// How often it falls silent after it has sounded.
int gaps(const std::vector<float>& x)
{
    int n = 0;
    bool sounded = false;
    std::size_t quiet = 0;
    for (const float v : x)
    {
        quiet = v == 0.0f ? quiet + 1 : 0;
        sounded = sounded || v != 0.0f;
        n += sounded && quiet == 200 ? 1 : 0;
    }
    return n;
}
} // namespace

TEST_CASE("deck: a seek, a cue or PLAY while the hand moves the song slowly", "[engine][deck][scratch]")
{
    // The hand's level is any number: the fade from it has to end on 0 or 1 all the same.
    for (const double speed : {0.03, 0.05, 0.08, 0.11, 0.14})
    {
        CAPTURE(speed);
        Song song(2000000, 44100, tone(200));
        Player player(song);
        auto& deck = *song.deck;
        (void) player.run(10);
        deck.setPlaying(true);
        (void) player.run(200);
        deck.grab(true);
        for (int i = 1; i <= 200; ++i)
        {
            deck.drag(i * speed * kBlockFrames);
            (void) player.run(1);
        }
        deck.seek(300000);
        const auto out = player.run(400);
        CHECK(peak(out) < 0.51f);
        CHECK(peak(out, 6400) > 0.49f);
        CHECK(deck.state().position ==
              Catch::Approx(300000 + 400 * kBlockFrames).margin(DeckSource::kFadeFrames + kBlockFrames));

        // NUDGE places the paused song, and PLAY comes under the moving finger.
        deck.grab(false);
        deck.setPlaying(false);
        deck.setNudge(true);
        (void) player.run(40);
        deck.grab(true);
        for (int i = 1; i <= 200; ++i)
        {
            deck.drag(i * 4 * speed * kBlockFrames);
            (void) player.run(1);
        }
        deck.setPlaying(true);
        const auto on = player.run(400);
        CHECK(peak(on) < 0.51f);
        CHECK(peak(on, 6400) > 0.49f);
    }
}

TEST_CASE("deck: STOP and PLAY of DriftOS leave a synced song where it is until the beats move", "[engine][deck][sync]")
{
    Song a(6000000, 44100, tone(300));
    const dsp::BeatGrid grid {44100 * 60.0 / 120.0, 5000};
    a.grid->publish(grid);
    {
        Rig rig;
        rig.songs = {&a};
        rig.type(0, 2, model::TrackType::Deck);
        REQUIRE(a.deck->installInto(*rig.bridge, 0, 2));
        a.deck->setSync(true);
        rig.run(137); // the engine's own beat is anywhere by now
        REQUIRE(rig.bridge->transport(engine::TransportCmd::Play));
        rig.run(10);
        a.deck->setPlaying(true);
        rig.run(1500);
        const auto before = a.deck->state().position;
        REQUIRE(rig.bridge->transport(engine::TransportCmd::Stop));
        const auto out = rig.run(1000);
        CHECK_FALSE(rig.e->transport().playing());
        CHECK(a.deck->state().position == Catch::Approx(before + 1000 * kBlockFrames * a.deck->state().speed).margin(40));
        CHECK(gaps(out) == 0);
        CHECK(worstStep(out) < 0.05f);
    }
}

TEST_CASE("deck: a synced song that had to wait for its file starts on the beat", "[engine][deck][sync]")
{
    const dsp::BeatGrid grid {44100 * 60.0 / 84.0, 5000};
    for (const std::int64_t place : {700000, 1300000, 2900000, 3333333, 4100000})
    {
        CAPTURE(place);
        Song song(6000000, 44100, tone(200));
        song.grid->publish(grid);
        Player player(song);
        auto& deck = *song.deck;
        player.ctx.bpm = 84;
        player.ctx.playing = true;
        player.ctx.ppqStart = 3.17;
        deck.setSync(true);
        (void) player.run(10);
        deck.setPlaying(true);
        (void) player.run(300);
        deck.seek(place);
        const auto out = slowly(player, 200, 1024); // sixteen times as fast as it plays
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.004);
        const std::vector<float> later(out.begin() + 64 * 5, out.end());
        CHECK(gaps(later) <= 1); // it starts once
    }
}

TEST_CASE("deck: another key asks for no more of the song than it reads", "[engine][deck][key]")
{
    for (const double tempo : {-30.0, 0.0, 40.0})
        for (const int key : {-12, 5, 12})
        {
            CAPTURE(tempo, key);
            Song song(2000000, 44100, tone(200)), whole(2000000, 44100, tone(200));
            Player player(song), other(whole);
            for (auto* p : {&player, &other})
            {
                p->song.deck->setTempo(tempo);
                (void) p->run(1);
            }
            (void) player.run(4, false);
            // A quarter of a second of it is enough to start …
            song.deck->seek(1000000);
            whole.deck->seek(1000000);
            song.deck->setKey(key);
            whole.deck->setKey(key);
            song.deck->setPlaying(true);
            whole.deck->setPlaying(true);
            (void) player.run(1, false);
            (void) other.run(4);
            std::int64_t frame = 0;
            std::uint32_t serial = 0;
            REQUIRE(song.window->asked(frame, serial));
            song.serve(1000000 + 11100);
            const auto out = player.run(25, false);
            CHECK(peak(out) > 0.4f);
            // … and what it plays then has no hole in it.
            CHECK(gaps(out) == 0);
            CHECK(worstStep(out) < 0.05f);
        }

    // A key while little is decoded ahead: it plays on.
    Song song(2000000, 44100, tone(200), 18);
    Player player(song);
    song.serve(60000);
    song.deck->setPlaying(true);
    (void) player.run(650, false); // 18,400 frames are left
    song.deck->setKey(4);
    const auto out = player.run(100, false);
    CHECK(gaps(out) == 0);
    CHECK(worstStep(out) < 0.04f);
}

TEST_CASE("deck: with the key moved the hand comes and goes without a click", "[engine][deck][scratch][key]")
{
    for (const int key : {-7, 3, 12})
    {
        CAPTURE(key);
        Song song(2000000, 44100, tone(150));
        Player player(song);
        auto& deck = *song.deck;
        deck.setKey(key);
        (void) player.run(10);
        deck.setPlaying(true);
        std::vector<float> out;
        const auto add = [&](int blocks) {
            const auto x = player.run(blocks);
            out.insert(out.end(), x.begin(), x.end());
        };
        for (int round = 0; round < 6; ++round)
        {
            add(200 + 7 * round);
            deck.grab(true);
            for (int i = 1; i <= 40; ++i)
            {
                deck.drag(i * 1.0 * kBlockFrames);
                add(1);
            }
            deck.grab(false);
        }
        add(300);
        CHECK(worstStep(out) < 0.05f); // 150 Hz an octave up moves 0.021 a frame
        CHECK(peak(out) < 0.8f);
    }
}

TEST_CASE("deck: another key is heard at once, without a click", "[engine][deck][key]")
{
    Song song(2000000, 44100, tone(300));
    Player player(song);
    (void) player.run(10);
    song.deck->setPlaying(true);
    (void) player.run(100);
    const auto steepest = [](int key) { return static_cast<float>(0.5 * 2.0 * kPi * 300.0 / 44100.0 * std::exp2(key / 12.0)); };
    int was = 0;
    for (const int key : {7, -5, 12, -12, 3, 0, -7})
    {
        CAPTURE(was, key);
        auto all = player.run(3);
        player.pad(DeckPad::Key, key);
        const auto out = player.run(32);
        // 6 ms after the pad it is all there …
        const std::vector<float> then(out.begin() + 256, out.begin() + 1600);
        CHECK(frequency(then, 0) == Catch::Approx(300.0 * std::exp2(key / 12.0)).epsilon(0.05));
        // … and the one went over into the other.
        all.insert(all.end(), out.begin(), out.end());
        CHECK(worstStep(all) < 1.3f * std::max(steepest(was), steepest(key)));
        CHECK(gaps(all) == 0);
        was = key;
        (void) player.run(50);
    }
    // Faster than any of them gets there.
    std::vector<float> out;
    for (int i = 0; i < 60; ++i)
    {
        player.pad(DeckPad::Key, std::array {5, -3, 12, 0, -12, 1}[static_cast<std::size_t>(i % 6)]);
        const auto x = player.run(1 + i % 3);
        out.insert(out.end(), x.begin(), x.end());
    }
    CHECK(worstStep(out) < 1.3f * steepest(12));
    CHECK(gaps(out) == 0);
}

TEST_CASE("deck: a synced start is on the beat with the NUDGE finger down", "[engine][deck][sync][nudge]")
{
    Song song(6000000, 44100, tone(200));
    const dsp::BeatGrid grid {44100 * 60.0 / 120.0, 5000};
    song.grid->publish(grid);
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.bpm = 124;
    player.ctx.playing = true;
    deck.setSync(true);
    deck.setNudge(true);
    (void) player.run(10);
    deck.seek(400000);
    (void) player.run(20);
    deck.grab(true);
    for (int i = 1; i <= 100; ++i)
    {
        deck.drag(i * 100.0);
        (void) player.run(1);
    }
    (void) player.run(200);
    deck.setPlaying(true);
    (void) player.run(200);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    deck.seek(900000); // … and so is a jump
    (void) player.run(200);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
}

TEST_CASE("deck: the tempo it tells is the one it is synced to, not the pull to the beat", "[engine][deck][sync]")
{
    Song song(6000000, 44100, tone(200));
    const dsp::BeatGrid grid {44100 * 60.0 / 120.0, 5000};
    song.grid->publish(grid);
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.bpm = 126;
    player.ctx.playing = true;
    deck.setSync(true);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(1000);
    player.ctx.ppqStart += 0.08; // less than it jumps for
    for (int i = 0; i < 400; ++i)
    {
        const auto from = deck.state().position;
        (void) player.run(1);
        REQUIRE(deck.state().speed == Catch::Approx(126.0 / 120.0).epsilon(1.0e-5));
        if (i > 20 && i < 100)
            CHECK(static_cast<double>(deck.state().position - from) / kBlockFrames ==
                  Catch::Approx(deck.state().speed + deck.state().bend).margin(0.02));
    }
}

TEST_CASE("deck: a tempo between half and twice the song's does not flip to and fro", "[engine][deck][sync]")
{
    Song song(6000000, 44100, tone(200));
    song.grid->publish({44100 * 60.0 / 124.0, 5000});
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.playing = true;
    deck.setSync(true);
    player.ctx.bpm = 124;
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(200);
    int flips = 0;
    double last = 0;
    for (int i = 0; i < 400; ++i) // a clock from outside that is never quite steady
    {
        player.ctx.bpm = 124 * 1.41421 + (i % 2 == 0 ? 0.4 : -0.4);
        (void) player.run(2);
        const double now = deck.state().speed;
        flips += last > 0 && std::abs(now - last) > 0.2 ? 1 : 0;
        last = now;
    }
    CHECK(flips <= 1);
}

TEST_CASE("deck: the hand's level is that of the song's own speed", "[engine][deck][scratch]")
{
    // Slow files played slowly: letting go is no step in level.
    Song song(400000, 8000, [](std::int64_t) { return 0.25; });
    Player player(song);
    auto& deck = *song.deck;
    deck.setTempo(-45);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(200);
    deck.grab(true);
    (void) player.run(200);
    deck.grab(false);
    const auto out = player.run(400);
    CHECK(out.back() == Catch::Approx(0.25).margin(0.001));
    CHECK(worstStep(out) < 0.02f);
}

namespace
{
// The song under a finger that reports 333 times a second, its reports handed over a screen frame at a time.
struct Finger
{
    static constexpr double kFrame = 1.0 / 59.5, kReport = 1.0 / 333.0;
    Finger(Song& song, bool withTimes) : player(song), timed(withTimes)
    {
        player.ctx.timeNs = kStart;
        (void) player.run(8);
        song.deck->seek(400000);
        run(30);
        song.deck->grab(true);
        run(200);
    }
    std::vector<float> run(int blocks)
    {
        std::vector<float> out;
        for (int i = 0; i < blocks; ++i)
        {
            player.ctx.timeNs = kStart + static_cast<std::int64_t>(blocksDone++ * kBlockFrames * 1.0e9 / 44100);
            const auto one = player.run(1);
            out.insert(out.end(), one.begin(), one.end());
        }
        return out;
    }
    // … where it is after so many seconds, for so long.
    std::vector<float> follow(const std::function<double(double)>& place, double seconds)
    {
        std::vector<float> out;
        const auto begin = kStart + static_cast<std::int64_t>(blocksDone * kBlockFrames * 1.0e9 / 44100);
        double next = kReport; // the next report
        for (int i = 0; i * kBlockFrames < seconds * 44100; ++i)
        {
            const double screen = std::floor(i * kBlockFrames / 44100.0 / kFrame) * kFrame;
            for (; next <= screen; next += kReport)
                player.song.deck->drag(place(next), timed ? begin + static_cast<std::int64_t>(next * 1.0e9) : 0);
            const auto one = run(1);
            out.insert(out.end(), one.begin(), one.end());
        }
        return out;
    }

    static constexpr std::int64_t kStart = 5'000'000'000;
    Player player;
    bool timed;
    int blocksDone = 0;
};

// How evenly a tone's cycles follow each other: the spread of their lengths, a share of the mean.
double unevenness(const std::vector<float>& x, std::size_t from)
{
    std::vector<double> at;
    for (auto i = from + 1; i < x.size(); ++i)
        if (x[i - 1] < 0.0f && x[i] >= 0.0f)
            at.push_back(static_cast<double>(i) - static_cast<double>(x[i] / (x[i] - x[i - 1])));
    REQUIRE(at.size() > 10);
    const double mean = (at.back() - at.front()) / static_cast<double>(at.size() - 1);
    double sum = 0.0;
    for (std::size_t i = 1; i < at.size(); ++i)
        sum += (at[i] - at[i - 1] - mean) * (at[i] - at[i - 1] - mean);
    return std::sqrt(sum / static_cast<double>(at.size() - 1)) / mean;
}
} // namespace

TEST_CASE("deck: a scratch follows the finger's own movement, not the screen's frames", "[engine][deck][scratch]")
{
    double spread[2] = {};
    for (const bool timed : {false, true})
    {
        Song song(2000000, 44100, tone(400), 18);
        Finger finger(song, timed);
        const auto out = finger.follow([](double t) { return 1.7 * 44100 * t; }, 1.2);
        CHECK(frequency(out, 20000) == Catch::Approx(680.0).epsilon(0.01));
        spread[timed] = unevenness(out, 20000);
        // As late as ever: 1.7 times the speed, and less than 40 ms behind.
        const double late = 1.2 - static_cast<double>(song.deck->state().position - 400000) / (1.7 * 44100);
        CHECK(late < 0.040);
    }
    CAPTURE(spread[0], spread[1]);
    CHECK(spread[1] < 0.03);
    CHECK(spread[1] < 0.3 * spread[0]);
}

TEST_CASE("deck: a scratch is heard soon after the finger sets off", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, [](std::int64_t) { return 0.5; }, 18);
    Finger finger(song, true);
    for (int again = 0; again < 3; ++again) // from rest each time, whichever way
    {
        const auto out = finger.follow([&](double t) { return (again % 2 == 0 ? 2.0 : -2.0) * 44100 * t; }, 0.1);
        const auto heard = std::find_if(out.begin(), out.end(), [](float x) { return x > 0.25f; });
        CHECK(static_cast<double>(heard - out.begin()) / 44100 < 0.031); // a screen frame of it is the reports' own way
        song.deck->grab(false);
        (void) finger.run(100);
        song.deck->grab(true);
        (void) finger.run(100);
    }
}

TEST_CASE("deck: a fast scratch brings back no tones from beyond the highest", "[engine][deck][scratch]")
{
    for (const auto& [speed, hz] : {std::pair {2.6, 11800.0}, {3.5, 9000.0}, {5.0, 6200.0}, {8.0, 3900.0}, {12.0, 3000.0}})
    {
        CAPTURE(speed, hz);
        for (const double sign : {1.0, -1.0})
        {
            Song song(2000000, 44100, tone(hz), 19);
            Player player(song);
            auto& deck = *song.deck;
            (void) player.run(8);
            deck.seek(400000);
            (void) player.run(30);
            deck.grab(true);
            for (int i = 1; i <= 260; ++i)
            {
                deck.drag(i * sign * speed * kBlockFrames);
                const auto out = player.run(1);
                if (i > 180)
                    CHECK(peak(out) < 0.002f); // it lies above 30 kHz now: −48 dB of it at most
            }
        }
        // … and what can be heard still is: a tone that ends up at 5 kHz.
        Song song(2000000, 44100, tone(5000 / speed), 19);
        Player player(song);
        auto& deck = *song.deck;
        (void) player.run(8);
        deck.seek(400000);
        (void) player.run(30);
        deck.grab(true);
        std::vector<float> out;
        for (int i = 1; i <= 260; ++i)
        {
            deck.drag(i * speed * kBlockFrames);
            const auto one = player.run(1);
            out.insert(out.end(), one.begin(), one.end());
        }
        CHECK(frequency(out, 180 * kBlockFrames) == Catch::Approx(5000).epsilon(0.005));
        CHECK(peak(out, 180 * kBlockFrames) == Catch::Approx(0.5).margin(0.02));
    }
}

TEST_CASE("deck: slowing down to a stop and turning, the hand's level has no step", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, [](std::int64_t) { return 0.5; }, 18);
    Finger finger(song, true);
    // To and fro three times a second: at each turn it is silent for a moment.
    const auto out = finger.follow([](double t) { return 4410 * (1.0 - std::cos(2.0 * kPi * 3.0 * t)); }, 2.0);
    CHECK(peak(out, 4000) == Catch::Approx(0.5).margin(0.001));
    CHECK(worstStep(out) < 0.006f);
    float corner = 0.0f; // where the level starts to fall or rise it bends, within a piece's 16 frames
    for (std::size_t i = 32; i < out.size(); ++i)
        corner = std::max(corner, std::fabs((out[i] - out[i - 16]) - (out[i - 16] - out[i - 32])));
    CHECK(corner < 0.05f);
}

TEST_CASE("deck: a finger's reports: too many at once, and the last grab's", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, tone(200), 18);
    Finger finger(song, true);
    auto& deck = *song.deck;
    const auto now = [&] { return finger.player.ctx.timeNs; };
    const auto from = deck.state().position;
    for (int i = 1; i <= 1000; ++i) // more than the queue holds
        deck.drag(i * 10, now() + i * 1000);
    (void) finger.run(300);
    CHECK(std::abs(deck.state().position - from - 10000) < 30);

    // Reports whose time has not come when the finger is lifted are not the next grab's.
    deck.drag(90000, now());
    deck.grab(false);
    deck.grab(true);
    (void) finger.run(300);
    CHECK(std::abs(deck.state().position - from - 10000) < 300);
    // … and the next grab's own count from it, whether the grab was seen before them or not.
    deck.grab(false);
    (void) finger.run(100);
    const auto next = deck.state().position;
    deck.grab(true);
    deck.drag(5000, now());
    (void) finger.run(300);
    CHECK(std::abs(deck.state().position - next - 5000) < 30);
    // A time from another clock, long gone or to come: at once.
    for (const std::int64_t strange : {std::int64_t {1}, now() + 3'600'000'000'000})
    {
        const auto at = deck.state().position;
        deck.drag(static_cast<double>(at - next) + 2000, strange);
        (void) finger.run(300);
        CHECK(std::abs(deck.state().position - at - 2000) < 30);
    }
}

TEST_CASE("deck: a hand on a paused song's cue can pull it back at once", "[engine][deck][scratch]")
{
    Song song(2000000, 44100, tone(200), 18);
    Player player(song);
    auto& deck = *song.deck;
    (void) player.run(8);
    deck.seek(700000);
    (void) player.run(30);
    const int restarts = song.restarts;
    deck.grab(true);
    (void) player.run(20);
    std::vector<float> out;
    for (int i = 1; i <= 100; ++i)
    {
        deck.drag(-i * 2.0 * kBlockFrames);
        const auto one = player.run(1);
        out.insert(out.end(), one.begin(), one.end());
    }
    CHECK(song.restarts == restarts);
    CHECK(frequency(out, 3200) == Catch::Approx(400).epsilon(0.03));
    CHECK(deck.state().position < 700000 - 9000);
}

TEST_CASE("deck: dragged back past what is kept, the song fades and goes on when it is decoded", "[engine][deck][scratch]")
{
    Song song(400000, 44100, [](std::int64_t) { return 0.25; }, 14); // a ring of 16,384 frames
    Player player(song);
    auto& deck = *song.deck;
    deck.seek(200000);
    (void) player.run(10);
    deck.setPlaying(true);
    (void) player.run(200);
    deck.grab(true);
    std::vector<float> out;
    for (int i = 1; i <= 400; ++i)
    {
        deck.drag(-i * 1.5 * kBlockFrames);
        const auto one = player.run(1);
        out.insert(out.end(), one.begin(), one.end());
    }
    CHECK(song.restarts > 2);
    CHECK(worstStep(out) < 0.02f);
}

TEST_CASE("deck: jumping to a cached hot cue plays immediately on block 0 and hands off seamlessly to SongWindow",
          "[engine][deck][cuecache]")
{
    constexpr std::int64_t kFrames = 120000;
    constexpr std::int64_t kCue = 50000;
    constexpr std::int64_t kPreTaps = 8;
    constexpr double kRate = 44100.0;
    const auto wave = tone(440.0, kRate, 0.5);

    auto window = std::make_shared<dsp::SongWindow>(15);
    auto grid = std::make_shared<dsp::SongGrid>();
    auto cueCache = std::make_shared<dsp::CueCache>();
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(dsp::CueCache::kSlotFrames) * 2);
    const std::int64_t start = kCue - kPreTaps;
    for (int i = 0; i < dsp::CueCache::kSlotFrames; ++i)
    {
        const auto s = static_cast<std::int16_t>(std::lround(wave(start + i) * 32767.0));
        pcm[static_cast<std::size_t>(i) * 2] = s;
        pcm[static_cast<std::size_t>(i) * 2 + 1] = s;
    }
    cueCache->write(1, start, pcm.data(), dsp::CueCache::kSlotFrames);

    auto* deck = new DeckSource(window, kFrames, kRate, grid, cueCache);
    deck->setHotCue(0, kCue);
    deck->setQuantize(false);

    // Seed SongWindow at frame 0 so frame kCue is outside the window.
    window->want(0);
    std::int64_t askedFrame = 0;
    std::uint32_t serial = 0;
    REQUIRE(window->asked(askedFrame, serial));
    window->restart(0, serial);
    std::vector<std::int16_t> head(2048 * 2);
    for (int i = 0; i < 2048; ++i)
    {
        const auto s = static_cast<std::int16_t>(std::lround(wave(i) * 32767.0));
        head[static_cast<std::size_t>(i) * 2] = s;
        head[static_cast<std::size_t>(i) * 2 + 1] = s;
    }
    REQUIRE(window->append(head.data(), 2048));

    engine::BlockContext ctx;
    ctx.sampleRate = kRate;
    ctx.frames = kBlockFrames;
    ctx.bpm = 120.0;

    // Trigger hot cue 0 while paused (gain == 0): block 0 jumps immediately into CueCache while SongWindow is unready.
    deck->hotCue(0);
    engine::StereoBlock b0;
    b0.clear();
    bool sounds0 = false;
    {
        base::rt::ScopedRealtimeThread rt;
        sounds0 = deck->render(ctx, b0.l, b0.r);
    }
    REQUIRE(sounds0);
    CHECK_FALSE(window->ready());
    CHECK_FALSE(deck->state().waiting);
    CHECK(deck->state().playing);

    // Verify block 0 is bit-exact against CueCache scaled by DeckSource's linear fade-in ramp.
    constexpr float kSlope = 1.0f / DeckSource::kFadeFrames;
    constexpr float kScale = 1.0f / 32768.0f;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        const float expected = static_cast<float>(pcm[static_cast<std::size_t>(kPreTaps + i) * 2]) * kScale *
                               std::clamp(kSlope * static_cast<float>(i + 1), 0.0f, 1.0f);
        CHECK(b0.l[i] == Catch::Approx(expected).margin(1e-6f));
        CHECK(b0.r[i] == Catch::Approx(expected).margin(1e-6f));
    }

    // Play several blocks from CueCache, then catch up SongWindow and continue well past kSlotFrames.
    std::int64_t at = 0;
    const auto serveWindow = [&] {
        std::int64_t f = 0;
        std::uint32_t s = 0;
        if (window->asked(f, s))
        {
            at = f;
            window->restart(at, s);
        }
        while (at < kFrames && window->ahead() < window->capacity() / 4 * 3)
        {
            const auto n = std::min<std::int64_t>({1024, kFrames - at});
            std::vector<std::int16_t> chunk(static_cast<std::size_t>(n) * 2);
            for (std::int64_t i = 0; i < n; ++i)
            {
                const auto v = static_cast<std::int16_t>(std::lround(wave(at + i) * 32767.0));
                chunk[static_cast<std::size_t>(i) * 2] = v;
                chunk[static_cast<std::size_t>(i) * 2 + 1] = v;
            }
            if (! window->append(chunk.data(), n))
                break;
            at += n;
        }
        if (at >= kFrames)
            window->finish();
    };

    std::vector<float> all(b0.l, b0.l + kBlockFrames);
    for (int b = 1; b < 250; ++b) // 250 * 64 = 16000 frames > kSlotFrames (11025)
    {
        if (b >= 8)
            serveWindow();
        engine::StereoBlock blk;
        blk.clear();
        bool sounds = false;
        {
            base::rt::ScopedRealtimeThread rt;
            sounds = deck->render(ctx, blk.l, blk.r);
        }
        REQUIRE(sounds);
        all.insert(all.end(), blk.l, blk.l + kBlockFrames);
    }

    CHECK(window->ready());
    CHECK_FALSE(deck->state().waiting);
    CHECK(deck->state().position > kCue + dsp::CueCache::kSlotFrames);
    CHECK(worstStep(all) < 0.05f);
    deck->release();
}

TEST_CASE("deck: a synced hot cue starts once, on the beat, whenever its pad is hit", "[engine][deck][cuecache][sync]")
{
    const dsp::BeatGrid grid {22050, 0}; // 120 BPM
    for (const double beat : {8.0, 8.2, 8.45, 8.55, 8.7, 8.85, 8.92, 8.95, 8.985})
    {
        CAPTURE(beat);
        Song song(2000000, 44100, [](std::int64_t) { return 0.25; }, 16, std::make_shared<dsp::CueCache>());
        song.grid->publish(grid);
        song.hotCue(0, 22050 * 40);
        Player player(song);
        player.ctx.bpm = 120;
        player.ctx.playing = true;
        player.ctx.ppqStart = beat;
        song.deck->setSync(true);
        song.deck->setQuantize(false);
        (void) player.run(1, false);
        song.deck->hotCue(0);
        auto out = player.run(20, false); // the stick takes 29 ms
        const auto place = song.deck->state().position;
        const auto rest = slowly(player, 400, 1024);
        out.insert(out.end(), rest.begin(), rest.end());
        const auto first = std::find_if(out.begin(), out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(out.end() - first > 20000);
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; }));
        if (beat < 8.3 || beat > 8.9) // what is kept of the cue has that place and enough after it, or it is close
            CHECK(first - out.begin() < kBlockFrames);
        if (beat > 8.9) // a little early: from the cue itself, and pulled in from there
        {
            CHECK(std::abs(place - (22050 * 40 + 20 * kBlockFrames)) < 32);
            (void) player.run(6000);
        }
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
    }
}

TEST_CASE("deck: two cached hot cues close together play as one piece", "[engine][deck][cuecache]")
{
    constexpr std::int64_t kCue = 50000;
    for (const int apart : {500, 4000, 10007})
    {
        CAPTURE(apart);
        Song song(400000, 44100, tone(440), 15, std::make_shared<dsp::CueCache>());
        song.hotCue(0, kCue);
        song.hotCue(1, kCue + apart);
        Player player(song);
        song.deck->setQuantize(false);
        song.deck->hotCue(1);
        const auto out = player.run((dsp::CueCache::kSlotFrames - 400) / kBlockFrames, false); // both slots end on the way
        CHECK_FALSE(song.window->ready());
        CHECK(peak(out, 200) > 0.49f);
        CHECK(worstStep(out) < 0.05f);
    }
}

TEST_CASE("deck: manual loop stays pinned across ring rollover and reloops after exit", "[engine][deck][loop]")
{
    Song song(800000, 44100, tone(207));
    Player player(song);
    auto& d = *song.deck;
    using A = base::LoopAction;
    d.setPlaying(true);
    player.run(1020);
    d.loop(A::In);
    player.run(501);
    REQUIRE(d.state().loop.pending());
    d.loop(A::Out);
    const auto seam = player.run(3000);
    auto s = d.state();
    REQUIRE(s.loop.active);
    CHECK(s.loop.in == 1020 * kBlockFrames);
    CHECK(s.loop.out == 1521 * kBlockFrames);
    CHECK(s.position == s.loop.in + (3000 % 501) * kBlockFrames);
    CHECK(song.restarts == 1);
    CHECK(worstStep(seam) < 0.07f);
    CHECK(peak(seam) > 0.45f);
    d.loop(A::Double);
    player.run(1);
    CHECK(d.state().loop.error == base::LoopError::Long);
    CHECK(d.state().loop.out == s.loop.out);
    d.loop(A::Reloop);
    player.run(1300);
    CHECK_FALSE(d.state().loop.active);
    CHECK(d.state().position > s.loop.out);
    d.loop(A::Reloop);
    player.run(20);
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
    CHECK(d.state().position >= s.loop.in);
    CHECK(d.state().position < s.loop.out);
    CHECK(song.restarts == 2);
}

TEST_CASE("deck: beat loops preserve fractional time through resizing and slip", "[engine][deck][loop]")
{
    Song song(1000000, 44100, tone(301), 19);
    Player player(song);
    auto& d = *song.deck;
    using A = base::LoopAction;
    d.setPlaying(true);
    player.run(360);
    d.loop(A::Auto, 32);
    player.run(1);
    CHECK(d.state().loop.error == base::LoopError::Grid);
    song.grid->publish({22050.25, 100});
    d.loop(A::Slip);
    d.loop(A::Auto, 32);
    const auto audio = player.run(2069);
    auto s = d.state();
    REQUIRE(s.loop.active);
    CHECK(s.loop.in == 22150);
    CHECK(s.loop.out == 110351);
    CHECK(s.loop.returning == 2430 * kBlockFrames);
    CHECK(s.position == s.loop.returning - 88201);
    CHECK(worstStep(audio) < 0.09f);
    d.loop(A::Half);
    player.run(1);
    CHECK(d.state().loop.out == 66250);
    CHECK(d.state().position == 2431 * kBlockFrames - 132302);
    d.loop(A::Double);
    player.run(1);
    CHECK(d.state().loop.out == s.loop.out);
    d.loop(A::Auto, 1);
    player.run(2200);
    s = d.state();
    CHECK(s.position >= s.loop.in);
    CHECK(s.position < s.loop.out + 1);
    CHECK(s.loop.returning == 4632 * kBlockFrames);
    d.loop(A::Reloop);
    player.run(1);
    CHECK_FALSE(d.state().loop.active);
    CHECK(d.state().position == 4633 * kBlockFrames);
    CHECK(d.state().loop.returning == -1);
    CHECK(song.restarts == 1);
}

TEST_CASE("deck: slip returns from pause, scratch and a held hot cue", "[engine][deck][loop]")
{
    Song song(300000, 44100, tone(215), 18);
    Player player(song);
    auto& d = *song.deck;
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    player.run(200);
    d.setPlaying(false);
    player.run(200);
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().loop.returning == 400 * kBlockFrames);
    d.setPlaying(true);
    player.run(100);
    CHECK(d.state().position == 500 * kBlockFrames);
    d.grab(true);
    player.run(100);
    d.grab(false);
    player.run(1);
    CHECK_FALSE(d.state().held);
    CHECK(d.state().position == 601 * kBlockFrames);
    d.setHotCue(3, 11000);
    player.hold(3, true);
    player.run(100);
    CHECK(d.state().position == 11000 + 100 * kBlockFrames);
    player.hold(3, false);
    player.run(1);
    CHECK(d.state().position == 702 * kBlockFrames);

    // Another cue taken meanwhile plays on when the first is let go; an empty one is set where the song is.
    d.setHotCue(4, 22000);
    player.hold(3, true);
    player.run(10);
    player.hold(4, true);
    player.hold(3, false);
    player.run(10);
    CHECK(d.state().position == 22000 + 10 * kBlockFrames);
    player.hold(4, false);
    player.run(1);
    CHECK(d.state().position == 723 * kBlockFrames);
    player.hold(5, true);
    player.hold(5, false);
    player.run(1);
    DeckSource::Mark mark;
    REQUIRE(d.nextMark(mark));
    CHECK(mark.hotCue == 5);
    CHECK(d.state().position == 724 * kBlockFrames);

    // Without SLIP the song stays where the cue took it.
    d.loop(base::LoopAction::Slip);
    player.hold(3, true);
    player.run(50);
    player.hold(3, false);
    player.run(50);
    CHECK(d.state().position == Catch::Approx(11000 + 100 * kBlockFrames).margin(2 * DeckSource::kFadeFrames));
}

TEST_CASE("deck: both decks loop on their own in one audio callback", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    std::array<std::unique_ptr<Song>, 2> songs;
    Rig rig;
    for (std::size_t i = 0; i < songs.size(); ++i)
    {
        auto& s = songs[i];
        s = std::make_unique<Song>(400000, 44100, tone(215), 19);
        rig.songs.push_back(s.get());
        rig.type(0, static_cast<int>(i), model::TrackType::Deck);
        REQUIRE(s->deck->installInto(*rig.bridge, 0, static_cast<int>(i)));
        s->grid->publish({22050, 0});
        s->deck->setPlaying(true);
        if (i % 2 == 0)
            s->deck->loop(A::Slip);
        s->deck->loop(A::Auto, 8 << i);
    }
    const auto audio = rig.run(3000);
    CHECK(peak(audio) > 0.15f);
    for (std::size_t i = 0; i < songs.size(); ++i)
    {
        const auto s = songs[i]->deck->state();
        CHECK(s.loop.active);
        CHECK(s.loop.slip == (i % 2 == 0));
        CHECK(s.loop.out == (22050 << i));
        CHECK(s.position == 3000 * kBlockFrames % (22050 << i));
        CHECK_FALSE(s.waiting);
    }
    songs[0]->deck->loop(A::Reloop);
    rig.run(1);
    CHECK_FALSE(songs[0]->deck->state().loop.active);
    CHECK(songs[0]->deck->state().position == 3001 * kBlockFrames);
    CHECK(songs[1]->deck->state().loop.active);
}

TEST_CASE("deck: retained loop history is not counted as a playback reserve", "[engine][deck][loop]")
{
    dsp::SongWindow ring(12);
    std::array<std::int16_t, 2 * 3072> pcm {};
    REQUIRE(ring.append(pcm.data(), 3072));
    REQUIRE(ring.hold(0, 2048));
    CHECK(ring.ahead() == 3072);
    CHECK(ring.playableAhead() == 1024);
    CHECK_FALSE(ring.append(pcm.data(), 1500));
    REQUIRE(ring.hold(2048));
    CHECK(ring.playableAhead() == 1024);
    CHECK(ring.append(pcm.data(), 1500));
}

TEST_CASE("deck: slip at file end stops on exit, a loop can finish on the last sample", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(44100, 44100, tone(300), 18); // both trial lengths fit the ring, only one fits the song
    Player player(song);
    auto& d = *song.deck;
    song.grid->publish({22050, 0});
    d.loop(A::Slip);
    d.loop(A::Auto, 16);
    player.run(10);
    d.setPlaying(true);
    player.run(1000);
    CHECK(d.state().playing);
    CHECK(d.state().position == 1000 * kBlockFrames - 44100);
    CHECK(d.state().loop.returning == 44100);
    d.loop(A::Double);
    player.run(1);
    CHECK(d.state().loop.error == base::LoopError::End);
    CHECK(d.state().loop.active);
    d.loop(A::Reloop);
    player.run(1);
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == 44100);
    player.run(4); // (the fade)
    d.setPlaying(true);
    player.run(10);
    CHECK(d.state().position == 10 * kBlockFrames);
}

TEST_CASE("deck: auto loops and straight playback recover a shared beat after long play", "[engine][deck][loop][sync]")
{
    using Action = base::LoopAction;
    const dsp::BeatGrid a {22050.25, 1200}, b {20700.40, 3200};
    Song looped(9000000, 44100, tone(300), 19), straight(9000000, 44100, tone(175), 18);
    Player loop(looped), song(straight);
    looped.grid->publish(a);
    straight.grid->publish(b);
    auto& d = *looped.deck;
    auto& other = *straight.deck;
    loop.ctx.bpm = song.ctx.bpm = 124;
    loop.ctx.playing = song.ctx.playing = true;
    loop.ctx.ppqStart = song.ctx.ppqStart = 1867.3;
    const auto run = [&](int blocks) {
        loop.run(blocks);
        song.run(blocks);
    };
    d.setPlaying(true);
    other.setPlaying(true);
    d.setSync(true);
    other.setSync(true);
    run(650);
    d.loop(Action::Auto, 32);
    run(30);
    REQUIRE(d.state().loop.active);
    const auto start = d.state().loop.in;
    const auto together = [&](const dsp::BeatGrid& grid, double unit) {
        const auto t = loop.ctx.playing ? loop.ctx.ppqStart : loop.ctx.beats;
        const auto x = off(loop, grid, t), y = off(song, b, t);
        CAPTURE(x, y, t, unit);
        CHECK(std::abs(y) < 0.004);
        CHECK(std::abs(std::remainder(x - y, unit)) < 0.005);
        const auto s = d.state();
        CHECK(s.loop.active);
        CHECK(s.loop.in == start);
        CHECK(s.position >= s.loop.in);
        CHECK(s.position <= s.loop.out);
        CHECK_FALSE(s.waiting);
    };
    together(a, 1);
    // A clock relocation while one player keeps repeating. Both must follow the same phase.
    loop.ctx.ppqStart += 0.34;
    song.ctx.ppqStart += 0.34;
    run(70);
    together(a, 1);
    d.setSync(false);
    d.setTempo(-5);
    run(810);
    d.setSync(true);
    run(100);
    together(a, 1);
    // A song started later and a loop that is re-entered off the beat.
    other.setPlaying(false);
    d.loop(Action::Reloop);
    run(130);
    d.loop(Action::Reloop);
    run(75);
    other.setPlaying(true);
    run(100);
    together(a, 1);
    // The decoder may refine the grid while the loop is active.
    const dsp::BeatGrid refined {21950.7, 3800};
    looped.grid->publish(refined);
    run(2400);
    together(refined, 1);
    CHECK(std::abs(static_cast<double>(d.state().loop.out - start) - refined.beat * 4) < 1.0);
    d.loop(Action::Slip);
    d.loop(Action::Auto, 4);
    loop.ctx.playing = song.ctx.playing = false;
    run(120);
    together(refined, 0.5);
    d.loop(Action::Half);
    loop.ctx.beats += 0.118;
    song.ctx.beats += 0.118;
    run(4500);
    together(refined, 0.25);
    d.loop(Action::Double);
    run(2500);
    together(refined, 0.5);
    d.loop(Action::Reloop);
    run(2000);
    CHECK_FALSE(d.state().loop.active);
    CHECK(std::abs(off(loop, refined, loop.ctx.beats)) < 0.005);
}

TEST_CASE("deck: auto loops and straight playback hold 16 beats for five minutes on the internal clock",
          "[engine][deck][loop][sync]")
{
    using Action = base::LoopAction;
    const auto signal = [](std::int64_t) { return 0.125; };
    Song looped(18000000, 44100, signal, dsp::SongWindow::kDefaultBits), straight(18000000, 44100, signal, 18);
    Player loop(looped), song(straight);
    const dsp::BeatGrid initial {22050.25, 1200}, refined {22042.3, 1220}, b {20700.40, 3200};
    looped.grid->publish(initial);
    straight.grid->publish(b);
    auto& d = *looped.deck;
    auto& other = *straight.deck;
    loop.ctx.playing = song.ctx.playing = false; // internal beats continue when the MIDI sequencer is stopped
    loop.ctx.bpm = song.ctx.bpm = 124;
    loop.ctx.beats = song.ctx.beats = 1867.3;
    const auto run = [&](int blocks) {
        loop.run(blocks);
        song.run(blocks);
    };
    d.setSync(true);
    other.setSync(true);
    d.setPlaying(true);
    other.setPlaying(true);
    run(650);
    d.loop(Action::Auto, 128);
    run(30);
    REQUIRE(d.state().loop.active);
    const auto start = d.state().loop.in;
    const int seeks = looped.restarts;
    const int tenSeconds = 10 * base::kEngineRate / kBlockFrames;
    for (int i = 0; i < 30; ++i)
    {
        if (i == 4)
            looped.grid->publish(refined);
        if (i == 12)
        {
            d.setSync(false);
            d.setTempo(-5);
            run(810);
            d.setSync(true);
        }
        if (i == 17)
        {
            other.setPlaying(false);
            run(941);
            other.setPlaying(true);
        }
        if (i == 21)
        {
            other.setSync(false);
            other.setTempo(3);
            run(1110);
            other.setSync(true);
        }
        run(tenSeconds);
        const auto& grid = i < 4 ? initial : refined;
        const auto x = off(loop, grid, loop.ctx.beats), y = off(song, b, song.ctx.beats);
        CAPTURE(i, x, y);
        const auto s = d.state();
        REQUIRE(s.loop.active);
        CHECK(s.loop.in == start);
        CHECK(std::abs(static_cast<double>(s.loop.out - start) - grid.beat * 16) < 1.0);
        CHECK(std::abs(x) < 0.004);
        CHECK(std::abs(y) < 0.004);
        CHECK(std::abs(x - y) < 0.005);
        CHECK_FALSE(s.waiting);
    }
    CHECK(looped.restarts == seeks);
}

TEST_CASE("deck: two 32-beat loops wrap in the normal song windows at 44.1 and 48 kHz", "[engine][deck][loop][sync]")
{
    using A = base::LoopAction;
    std::array<std::unique_ptr<Song>, 2> songs;
    Rig rig;
    for (std::size_t i = 0; i < songs.size(); ++i)
    {
        const int rate = i % 2 == 0 ? 44100 : 48000;
        auto& s = songs[i];
        s = std::make_unique<Song>(rate * 60, rate, [](std::int64_t) { return 0.125; }, dsp::SongWindow::kDefaultBits);
        rig.songs.push_back(s.get());
        rig.type(0, static_cast<int>(i), model::TrackType::Deck);
        REQUIRE(s->deck->installInto(*rig.bridge, 0, static_cast<int>(i)));
        s->grid->publish({rate * 0.5, 0});
        s->deck->setSync(true);
        s->deck->setPlaying(true);
        s->deck->loop(A::Auto, 256);
    }
    const auto audio = rig.run(13000);
    CHECK(peak(audio) > 0.05f);
    double phase = 0;
    for (const auto& s : songs)
    {
        const auto status = s->deck->state();
        REQUIRE(status.loop.active);
        CHECK(status.loop.in == 0);
        CHECK(status.loop.out == static_cast<std::int64_t>(s->rate * 16));
        CHECK_FALSE(status.waiting);
        CHECK(s->restarts == 1);
        const double seconds = static_cast<double>(status.position) / s->rate;
        if (s == songs.front())
            phase = seconds;
        CHECK(seconds > 0);
        CHECK(seconds < 8);
        CHECK(std::abs(seconds - phase) < 0.001);
        s->deck->loop(A::Double);
    }
    rig.run(1);
    for (const auto& s : songs)
    {
        const auto status = s->deck->state();
        CHECK(status.loop.error == base::LoopError::Long);
        CHECK(status.loop.active);
        CHECK(status.loop.out == static_cast<std::int64_t>(s->rate * 16));
    }
}

TEST_CASE("deck: grid changes respect the window limit and free loop marks", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(500000, 44100, tone(210), 17);
    Player player(song);
    auto& d = *song.deck;
    song.grid->publish({16000, 0});
    d.loop(A::Auto, 32);
    d.setPlaying(true);
    player.run(100);
    REQUIRE(d.state().loop.out == 64000);
    song.grid->publish({16700, 0}); // four beats would exceed the 65536-frame limit
    player.run(1);
    CHECK(d.state().loop.error == base::LoopError::Long);
    CHECK(d.state().loop.active);
    CHECK(d.state().loop.out == 64000);
    d.loop(A::Auto, 16);
    player.run(1);
    REQUIRE(d.state().loop.out == 33400);
    d.setQuantize(false);
    d.loop(A::In);
    player.run(101);
    d.loop(A::Out);
    player.run(1);
    const auto manual = d.state().loop;
    REQUIRE(manual.active);
    REQUIRE(manual.out - manual.in == 101 * kBlockFrames);
    d.setSync(true);
    song.grid->publish({17100.25, 520});
    player.run(850);
    CHECK(d.state().loop.in == manual.in);
    CHECK(d.state().loop.out == manual.out);
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
}

TEST_CASE("deck: with SLIP a pad in SLICE and a finger on the screen hold a hot cue", "[engine][deck][loop]")
{
    Song song(400000, 44100, tone(300), 18);
    Rig rig;
    rig.songs = {&song};
    rig.type(0, 2, model::TrackType::Deck);
    REQUIRE(song.deck->installInto(*rig.bridge, 0, 2));
    song.deck->setHotCue(6, 30000);
    auto& router = rig.e->router();
    router.setSelected(2);
    router.setPadMode(engine::notes::PadMode::Slice);
    song.deck->loop(base::LoopAction::Slip);
    song.deck->setPlaying(true);
    rig.run(100);
    REQUIRE(song.deck->state().position == 100 * kBlockFrames);
    rig.pad(6, 100);
    rig.run(50);
    CHECK(song.deck->state().position == 30000 + 50 * kBlockFrames);
    router.setPadMode(engine::notes::PadMode::Play); // its release still belongs to the cue
    rig.pad(6, 0);
    rig.run(10);
    CHECK(song.deck->state().position == 160 * kBlockFrames);
    CHECK(song.deck->state().playing);

    engine::notes::LiveNote touch;
    touch.track = 2;
    touch.key = model::kFirstDeckCue + 6;
    touch.deckCueScene = 0;
    touch.velocity = 100;
    REQUIRE(rig.bridge->postNote(touch));
    rig.run(20);
    CHECK(song.deck->state().position == 30000 + 20 * kBlockFrames);
    touch.velocity = 0;
    REQUIRE(rig.bridge->postNote(touch));
    rig.run(20);
    CHECK(song.deck->state().position == 200 * kBlockFrames);

    // A MIDI note has no end here: the song goes on from the cue, SLIP or not.
    engine::midi_rt::MidiInEvent msg;
    msg.size = 3;
    for (const int velocity : {100, 0})
    {
        msg.bytes[0] = 0x92, msg.bytes[1] = model::kFirstDeckCue + 6, msg.bytes[2] = static_cast<std::uint8_t>(velocity);
        rig.e->midi().injectAt(msg, static_cast<double>(rig.e->blocks() * kBlockFrames));
        rig.run(20);
    }
    CHECK(song.deck->state().position == 30000 + 40 * kBlockFrames - DeckSource::kFadeFrames);
}

TEST_CASE("deck: a jump by beats keeps the song's place in the beat, inside the file", "[engine][deck][loop]")
{
    constexpr double kBeat = 20671.3;
    Song song(30 * 20672, 44100, tone(200), dsp::SongWindow::kDefaultBits);
    Player player(song);
    song.grid->publish({kBeat, 100});
    auto& d = *song.deck;
    const auto place = [&] { return static_cast<double>(d.state().position); };
    d.setPlaying(true);
    auto out = player.run(700);
    REQUIRE(place() == 700 * kBlockFrames);
    double expected = place();
    for (const int beats : {4, 16, -4, -16, 1})
    {
        CAPTURE(beats);
        d.jumpBeats(beats);
        const auto more = player.run(50);
        out.insert(out.end(), more.begin(), more.end());
        expected += beats * kBeat + 50 * kBlockFrames;
        CHECK(std::abs(place() - expected) <= 1.0);
        CHECK(d.state().playing);
        CHECK(song.restarts == 1);
    }
    CHECK(worstStep(out) < 0.06f); // 32 frames from one place of the wave to another

    // Before the start and past the end there is nothing: as far as whole beats go.
    d.jumpBeats(-64);
    player.run(1);
    CHECK(place() >= kBlockFrames);
    CHECK(place() < kBeat + kBlockFrames);
    d.jumpBeats(64);
    player.run(1);
    CHECK(d.state().playing);
    CHECK(place() > static_cast<double>(song.frames) - kBeat - 1);

    // It ends a loop; paused, the song stays paused.
    d.jumpBeats(-20);
    d.loop(base::LoopAction::Auto, 8);
    player.run(4);
    REQUIRE(d.state().loop.active);
    d.jumpBeats(1);
    player.run(4);
    CHECK_FALSE(d.state().loop.active);
    d.setPlaying(false);
    player.run(10);
    expected = place() + 2 * kBeat;
    d.jumpBeats(2);
    CHECK(peak(player.run(4)) == 0.0f);
    CHECK(std::abs(place() - expected) <= 1.0);
    CHECK_FALSE(d.state().playing);

    song.grid->publish({});
    player.run(1);
    d.jumpBeats(4);
    player.run(1);
    CHECK(std::abs(place() - expected) <= 1.0);
}

// What SLIP keeps going on unheard, brought back when the decoder is elsewhere by then.
TEST_CASE("deck: a slip return the decoder has to fetch fades, and the song comes back on time", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(3000000, 44100, tone(200), 16); // 65536 frames: a loop or a cue is soon out of its reach
    Player player(song);
    auto& d = *song.deck;
    song.grid->publish({22050, 0});
    d.setHotCue(3, 2000000);
    d.loop(A::Slip);
    d.setPlaying(true);
    std::vector<float> all;
    std::int64_t blocks = 0;
    const auto run = [&](int n, bool serve = true) {
        const auto out = player.run(n, serve);
        all.insert(all.end(), out.begin(), out.end());
        blocks += n;
        return out;
    };
    const auto comesBack = [&] {
        const auto gone = run(30, false); // … the stick takes its time
        CHECK(std::abs(gone[0]) > 0.0f); // it fades, no cut
        CHECK(d.state().playing);
        CHECK(d.state().waiting);
        CHECK(d.state().loop.returning == -1);
        CHECK(std::abs(d.state().position - blocks * kBlockFrames) <= 1); // and is seen to go on
        run(30);
        CHECK_FALSE(d.state().waiting);
        CHECK(std::abs(d.state().position - blocks * kBlockFrames) <= 1);
        CHECK(peak(run(10)) > 0.45f);
    };
    run(700);
    player.hold(3, true);
    run(1500);
    REQUIRE(d.state().position > 2000000);
    player.hold(3, false);
    comesBack();
    d.loop(A::Auto, 8);
    run(2500); // the song is far ahead of the loop by now
    REQUIRE(d.state().loop.active);
    d.loop(A::Reloop);
    comesBack();
    d.loop(A::Reloop); // the loop is gone from the window: it starts from its beginning
    run(20, false);
    run(40);
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
    CHECK(d.state().position >= d.state().loop.in);
    CHECK(d.state().position < d.state().loop.out);
    CHECK(worstStep(all) < 0.05f);

    // Paused, it is just there.
    d.setPlaying(false);
    run(20);
    d.loop(A::Reloop);
    run(20);
    CHECK_FALSE(d.state().playing);
    CHECK(peak(run(5)) == 0.0f);
}

TEST_CASE("deck: a jump by beats the decoder has to fetch still lands on the beat", "[engine][deck][loop]")
{
    constexpr double kBeat = 22050.5;
    Song song(3000000, 44100, tone(200), 16);
    Player player(song);
    song.grid->publish({kBeat, 0});
    auto& d = *song.deck;
    d.setPlaying(true);
    auto out = player.run(8000);
    double expected = 8000.0 * kBlockFrames;
    for (const int beats : {-16, 16, -4})
    {
        CAPTURE(beats);
        d.jumpBeats(beats);
        for (const bool served : {false, true})
        {
            const auto more = player.run(40, served);
            out.insert(out.end(), more.begin(), more.end());
        }
        expected += beats * kBeat + 80 * kBlockFrames;
        CHECK_FALSE(d.state().waiting);
        CHECK(std::abs(static_cast<double>(d.state().position) - expected) <= 1.0);
    }
    CHECK(worstStep(out) < 0.05f);
}

TEST_CASE("deck: with SYNC a hot cue held in SLIP lands on the beat, and so does the song's return",
          "[engine][deck][loop][sync]")
{
    const dsp::BeatGrid grid {22050, 0};
    for (const bool slip : {false, true})
        for (const std::int64_t cue : {std::int64_t {22050} * 20, std::int64_t {22050} * 90}) // near, and to be fetched
        {
            CAPTURE(slip, cue);
            Song song(4000000, 44100, tone(200), 17);
            Player player(song);
            song.grid->publish(grid);
            auto& d = *song.deck;
            d.setHotCue(2, cue);
            d.setSync(true);
            player.ctx.bpm = 126;
            player.ctx.playing = true;
            player.ctx.ppqStart = 3.9;
            if (slip)
                d.loop(base::LoopAction::Slip);
            d.setPlaying(true);
            player.run(600);
            REQUIRE(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            while (std::abs(std::remainder(player.ctx.ppqStart - 0.18, 1.0)) > 0.002)
                player.run(1); // pressed late, by more than SYNC would pull in
            player.hold(2, true);
            auto out = player.run(90);
            CHECK(std::abs(d.state().position - cue) < 22050 + 90 * 70);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK((d.state().loop.returning >= 0) == slip);
            const auto held = player.run(300);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK(peak(held) > 0.45f);
            player.ctx.ppqStart += 0.3; // somebody moves DriftOS's beats meanwhile
            player.run(60);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            player.hold(2, false);
            out = player.run(120);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK(worstStep(out) < 0.05f);
        }
}

TEST_CASE("deck: with SYNC a loop set by hand on the beat stays on it", "[engine][deck][loop][sync]")
{
    using A = base::LoopAction;
    dsp::BeatGrid grid {22050.4, 700};
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish(grid);
    auto& d = *song.deck;
    d.setSync(true);
    player.ctx.bpm = 123;
    player.ctx.playing = true;
    player.ctx.ppqStart = 11.4;
    d.setPlaying(true);
    player.run(900);
    d.loop(A::In);
    player.run(1300); // two beats, and some
    d.loop(A::Out);
    player.run(10);
    auto loop = d.state().loop;
    REQUIRE(loop.active);
    const auto beats = std::round(static_cast<double>(loop.out - loop.in) / grid.beat);
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - beats * grid.beat) <= 1.0);
    player.run(9000);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    d.loop(A::Reloop);
    player.run(217);
    d.loop(A::Reloop); // anywhere in the beat
    player.run(100);
    CHECK(d.state().loop.active);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    player.ctx.ppqStart += 0.31;
    player.run(80);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    d.loop(A::Half);
    player.run(500);
    loop = d.state().loop;
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - 0.5 * beats * grid.beat) <= 1.0);
    // The grid is refined: it keeps its beats.
    grid.beat = 22061.0;
    song.grid->publish(grid);
    player.run(500);
    loop = d.state().loop;
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - 0.5 * beats * grid.beat) <= 1.0);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);

    // Marks off the beat are a loop of that length and no other: it goes its own way.
    d.loop(A::Reloop);
    d.setQuantize(false);
    player.run(33);
    d.loop(A::In);
    player.run(250);
    d.loop(A::Out);
    player.run(3000);
    loop = d.state().loop;
    CHECK(loop.active);
    CHECK(static_cast<double>(loop.out - loop.in) == Catch::Approx(250 * kBlockFrames * 123 / 120.0).epsilon(0.02));
}

TEST_CASE("deck: SLIP's song goes on while its loop is paused, and PLAY starts a song that ended meanwhile",
          "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(400000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.loop(A::Slip);
    d.setPlaying(true);
    player.run(400);
    d.loop(A::Auto, 8);
    player.run(500);
    d.setPlaying(false);
    player.run(300);
    CHECK(d.state().loop.returning == 1200 * kBlockFrames);
    d.setPlaying(true);
    player.run(500);
    CHECK(d.state().loop.active); // the loop goes on where it was
    CHECK(d.state().position < d.state().loop.out);
    d.loop(A::Reloop);
    player.run(1);
    CHECK(d.state().position == 1701 * kBlockFrames);

    d.setPlaying(false);
    player.run(6000); // beyond the end
    d.setPlaying(true);
    player.run(20);
    CHECK(d.state().playing);
    CHECK(d.state().position == 20 * kBlockFrames);
    CHECK(peak(player.run(5)) > 0.45f);
}

TEST_CASE("deck: a hot cue held to the file's end does not stop SLIP's song", "[engine][deck][loop]")
{
    Song song(400000, 44100, tone(200), 19);
    Player player(song);
    auto& d = *song.deck;
    d.setHotCue(1, 395000);
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    player.run(100);
    player.hold(1, true);
    player.run(200);
    CHECK_FALSE(d.state().playing);
    player.hold(1, false);
    player.run(10);
    CHECK(d.state().playing);
    CHECK(d.state().position == 310 * kBlockFrames);
    CHECK(peak(player.run(10)) > 0.45f);
}

TEST_CASE("deck: leaving a loop whose song has ended meanwhile is no cut", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(150000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.loop(A::Slip);
    d.setPlaying(true);
    auto out = player.run(400);
    d.loop(A::Auto, 8);
    for (const int n : {4000, 0, 30})
    {
        const auto more = player.run(n);
        out.insert(out.end(), more.begin(), more.end());
        if (n == 0)
            d.loop(A::Reloop);
    }
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == song.frames);
    CHECK(worstStep(out) < 0.05f);
    d.setPlaying(true);
    player.run(10);
    CHECK(d.state().position == 10 * kBlockFrames);
}

TEST_CASE("deck: LOOP IN right after a jump marks a place the decoder has", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.setPlaying(true);
    player.run(100);
    d.seek(22050 * 60 + 5000); // the beat is just behind it, and was never decoded
    player.run(10);
    REQUIRE(song.restarts == 2);
    d.loop(A::In);
    player.run(700);
    d.loop(A::Out);
    const auto out = player.run(2000);
    const auto s = d.state();
    REQUIRE(s.loop.active);
    CHECK(s.loop.in % 22050 == 0);
    CHECK(song.restarts == 2);
    CHECK_FALSE(s.waiting);
    CHECK(peak(out, out.size() - 400) > 0.45f);
    CHECK(worstStep(out) < 0.05f);
}

TEST_CASE("deck: a loop in another key has no click and no hole", "[engine][deck][loop][key]")
{
    using A = base::LoopAction;
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22000, 0}); // whole waves in a beat are not to be had at 200 Hz: the seam is a real one
    auto& d = *song.deck;
    player.pad(engine::notes::DeckPad::Key, 5);
    d.setPlaying(true);
    player.run(600);
    for (const int eighths : {8, 2, 1})
    {
        CAPTURE(eighths);
        d.loop(A::Auto, eighths);
        const auto out = player.run(3000);
        CHECK(d.state().loop.active);
        CHECK(worstStep(out) < 0.09f);
        for (std::size_t i = 0; i + 1024 <= out.size(); i += 1024)
        {
            float most = 0.0f;
            for (std::size_t k = i; k < i + 1024; ++k)
                most = std::max(most, std::fabs(out[k]));
            REQUIRE(most > 0.25f);
        }
    }
}

TEST_CASE("deck: with SYNC a loop whose beginning is no longer decoded starts once, on the beat",
          "[engine][deck][loop][sync]")
{
    const double bpm = GENERATE(90.0, 128.0);
    const dsp::BeatGrid grid {60.0 * 44100 / bpm, 300};
    for (int k = 0; k < 16; ++k)
    {
        CAPTURE(bpm, k);
        Song song(4000000, 44100, [](std::int64_t) { return 0.25; }, 18);
        song.grid->publish(grid);
        Player player(song);
        player.ctx.bpm = bpm;
        player.ctx.playing = true;
        auto& d = *song.deck;
        d.setSync(true);
        d.setPlaying(true);
        (void) player.run(300);
        d.loop(base::LoopAction::Auto, 32);
        (void) player.run(40);
        d.loop(base::LoopAction::Reloop); // out of it, and far away
        (void) player.run(1);
        d.seek(3000000);
        (void) player.run(400 + 11 * k); // anywhere in the beat
        d.loop(base::LoopAction::Reloop);
        auto out = player.run(7, false); // the stick takes 10 ms …
        const auto rest = slowly(player, 3000, 20 * kBlockFrames); // … and decodes twenty times as fast as it plays
        out.insert(out.end(), rest.begin(), rest.end());
        CHECK(d.state().loop.active);
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
        const auto silent = std::find(out.begin(), out.end(), 0.0f);
        const auto first = std::find_if(silent, out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(first != out.end());
        CHECK(first - silent < 44100); // soon
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; })); // for good
    }
}

TEST_CASE("deck: a song that runs on while a slow stick seeks is caught up with", "[engine][deck][loop]")
{
    const dsp::BeatGrid grid {22050, 0};
    Song song(8000000, 44100, [](std::int64_t) { return 0.25; }, 19);
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    d.setPlaying(true);
    (void) player.run(100);
    d.jumpBeats(200);
    (void) player.run(700, false); // a second
    std::int64_t margin = 0;
    for (int b = 0; b < 400 && d.state().waiting; ++b)
    {
        margin = song.window->playableAhead(); // what the streamer goes by (SongFeed::urgent)
        CHECK(margin < 44100);
        (void) slowly(player, 1, 4 * kBlockFrames);
    }
    CHECK_FALSE(d.state().waiting);
    CHECK(margin < 22050); // it counts from where the song is by now
}

TEST_CASE("deck: LOOP OUT on the last beat of a file that is cut to length", "[engine][deck][loop]")
{
    const dsp::BeatGrid grid {22050.4, 0};
    Song song(static_cast<std::int64_t>(64 * grid.beat), 44100, tone(200), 19); // a fraction short of 64 beats
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    d.seek(static_cast<std::int64_t>(60 * grid.beat) + 20);
    d.setPlaying(true);
    (void) player.run(10);
    d.loop(base::LoopAction::In);
    (void) player.run(static_cast<int>(3.8 * grid.beat / kBlockFrames));
    d.loop(base::LoopAction::Out);
    (void) player.run(4);
    CHECK(d.state().loop.error == base::LoopError::None);
    CHECK(d.state().loop.active);
    CHECK(d.state().loop.out == song.frames);
    (void) player.run(2000);
    CHECK(d.state().playing);
}

TEST_CASE("deck: SHIFT and its pad stop a song that is still on its way, SLIP's too", "[engine][deck][loop]")
{
    Song song(4000000, 44100, tone(200), 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    const auto choke = [&] {
        engine::notes::NoteEvent e;
        e.kind = engine::notes::NoteKind::Choke;
        e.pad = 2;
        d.push(e);
    };
    d.setPlaying(true);
    (void) player.run(100);
    d.jumpBeats(100);
    (void) player.run(50, false);
    choke();
    (void) player.run(1, false);
    const auto place = d.state().position;
    (void) player.run(50, false);
    CHECK(d.state().position == place);
    (void) player.run(50);
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == place);

    d.loop(base::LoopAction::Slip);
    d.setHotCue(1, 500000);
    d.setPlaying(true);
    (void) player.run(50);
    player.hold(1, true);
    (void) player.run(50);
    choke();
    (void) player.run(50);
    player.hold(1, false);
    (void) player.run(50);
    CHECK_FALSE(d.state().playing);
}

TEST_CASE("deck: a finger on a loop in SLIP takes the song where it is heard, and lets it go where it would be",
          "[engine][deck][loop][scratch]")
{
    Song song(8000000, 44100, tone(200), 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    (void) player.run(400);
    d.loop(base::LoopAction::Auto, 8);
    (void) player.run(4000); // its song is far beyond what is decoded
    const auto s = d.state();
    REQUIRE(s.loop.returning > song.window->end());
    d.grab(true);
    const auto out = player.run(4);
    CHECK(worstStep(out) < 0.05f);
    CHECK(d.state().held);
    CHECK(d.state().position >= s.loop.in);
    CHECK(d.state().position < s.loop.out + 4 * kBlockFrames);
    (void) player.run(100);
    d.grab(false);
    (void) player.run(400);
    CHECK(d.state().position == 4904 * kBlockFrames);
    CHECK(d.state().loop.returning == -1);
}

TEST_CASE("deck: with SYNC a kept hot cue held in SLIP starts once, on the beat", "[engine][deck][cuecache][loop][sync]")
{
    const dsp::BeatGrid grid {22050, 0};
    for (int k = 0; k < 24; ++k)
    {
        CAPTURE(k);
        Song song(4000000, 44100, [](std::int64_t) { return 0.25; }, 17, std::make_shared<dsp::CueCache>());
        song.grid->publish(grid);
        song.hotCue(0, 22050 * 100);
        Player player(song);
        player.ctx.bpm = 120;
        player.ctx.playing = true;
        auto& d = *song.deck;
        d.setSync(true);
        d.loop(base::LoopAction::Slip);
        d.setPlaying(true);
        (void) player.run(300 + 15 * k);
        player.hold(0, true);
        auto out = player.run(20, false); // the stick takes 29 ms
        const auto rest = slowly(player, 1200, 1024);
        out.insert(out.end(), rest.begin(), rest.end());
        const auto silent = std::find(out.begin(), out.end(), 0.0f);
        const auto first = std::find_if(silent, out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(out.end() - first > 44100);
        CHECK(first - silent < 22050);
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; }));
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.05); // (close to it, it is pulled in)
        CHECK(d.state().position > 22050 * 99);
        const auto away = d.state().loop.returning;
        player.hold(0, false);
        (void) slowly(player, 800, 20 * kBlockFrames);
        CHECK(std::abs(d.state().position - (away + 800 * kBlockFrames)) < 64);
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
    }
}

TEST_CASE("deck: a loop far ahead of the song starts as soon as the stick has it", "[engine][deck][loop]")
{
    Song song(8000000, 44100, [](std::int64_t) { return 0.25; }, 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    const bool sync = GENERATE(false, true);
    d.setSync(sync);
    player.ctx.bpm = 120;
    d.seek(22050 * 200);
    d.setPlaying(true);
    (void) player.run(300);
    d.loop(base::LoopAction::Auto, 32);
    (void) player.run(50);
    d.loop(base::LoopAction::Reloop);
    (void) player.run(1);
    d.seek(0);
    (void) player.run(300);
    d.loop(base::LoopAction::Reloop);
    (void) player.run(7, false);
    (void) slowly(player, 500, 20 * kBlockFrames); // 0.7 s
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
    CHECK(peak(slowly(player, 10, 20 * kBlockFrames)) > 0.24f);
}

TEST_CASE("deck: a loop at the end of a file that is cut to length keeps its beats when the grid is refined",
          "[engine][deck][loop][sync]")
{
    Song song(static_cast<std::int64_t>(64 * 22050.4), 44100, tone(200), 19);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    d.seek(22050 * 60);
    d.setPlaying(true);
    (void) player.run(10);
    d.loop(base::LoopAction::Auto, 32);
    (void) player.run(10);
    REQUIRE(d.state().loop.active);
    const auto first = d.state().loop.in;
    song.grid->publish({(static_cast<double>(song.frames - first) + 0.6) / 4, static_cast<double>(first)});
    (void) player.run(10);
    CHECK(d.state().loop.error == base::LoopError::None);
    CHECK(d.state().loop.out == song.frames);
    d.loop(base::LoopAction::Half); // still so many beats
    (void) player.run(10);
    CHECK(std::abs(d.state().loop.out - d.state().loop.in - (song.frames - first) / 2) <= 1);
}
