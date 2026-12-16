// domain::sendhint: what counts as modulating SEND AMOUNT (LFO DEST, DEST 2, ENV DEST, AT DEST, the AFTERTOUCH
// SETTING places of a track using AT MAPPINGS, a touch strip USER row where the strip acts), why a send cannot be heard
// (FX MODE MASTER, SEND FX NONE, SEND RETURN 0, POST tap with VOLUME 0), and the monitor that reports each track once
// per change, again after reset() (a project opened).
#include "domain/SendHint.h"

#include "model/Project.h"
#include "model/RibbonLaw.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>

namespace sh = domain::sendhint;

namespace
{
constexpr int kHeld = static_cast<int>(model::ribbon::ApplyTo::HeldPads);
constexpr int kAll = static_cast<int>(model::ribbon::ApplyTo::AllTracks);

// A new project whose scene 1 send is heard (a SEND FX in place: a new project has none).
std::unique_ptr<model::Project> heard()
{
    auto p = model::newProject();
    p->scenes[0].sendFx.type = model::EffectType::Reverb;
    return p;
}
model::Track& track(model::Project& p, int t) { return p.scenes[0].tracks[static_cast<std::size_t>(t)]; }
} // namespace

TEST_CASE("send hint: what modulates SEND AMOUNT", "[send-hint]")
{
    auto p = heard();
    for (int t = 0; t < base::kTracks; ++t)
        CHECK_FALSE(sh::modulated(*p, 0, t, true)); // a new project: nothing

    for (const auto dest : model::kTrackModDestinations) // LFO DEST, DEST 2, ENV DEST, AT DEST
    {
        auto& t = track(*p, 2);
        t.lfo.*dest = "send.amount";
        CHECK(sh::modulated(*p, 0, 2, false));
        CHECK_FALSE(sh::modulated(*p, 1, 2, false)); // another scene's track 3
        t.lfo.*dest = "track.volume";
        CHECK_FALSE(sh::modulated(*p, 0, 2, false));
        t.lfo.*dest = "";
    }

    track(*p, 4).lfo.destination = "send.amount";
    for (const auto type : {model::TrackType::Midi, model::TrackType::As1})
    {
        track(*p, 4).type = type; // their SEND is a CC the device plays
        CHECK_FALSE(sh::modulated(*p, 0, 4, true));
    }
    for (const auto type : {model::TrackType::Thru, model::TrackType::Plugin})
    {
        track(*p, 4).type = type;
        CHECK(sh::modulated(*p, 0, 4, false));
    }

    p->ribbon.aftertouch[5].target = "send.amount"; // an AFTERTOUCH SETTING place
    CHECK_FALSE(sh::modulated(*p, 0, 6, false));    // the track does not use AT MAPPINGS
    track(*p, 6).lfo.useAftertouchMappings = true;
    CHECK(sh::modulated(*p, 0, 6, false));
    track(*p, 6).type = model::TrackType::Thru; // AT MAPPINGS are a sample track's
    CHECK_FALSE(sh::modulated(*p, 0, 6, false));

    p->ribbon.user[1][7].target = "send.amount"; // a touch strip USER2 row
    CHECK(sh::modulated(*p, 0, 9, true));
    CHECK_FALSE(sh::modulated(*p, 0, 9, false)); // the strip does not act on that track
}

TEST_CASE("send hint: why a send cannot be heard", "[send-hint]")
{
    auto p = heard();
    CHECK(sh::silentReason(*p, 0, 3).empty());

    p->scenes[0].routing.fxMode = model::FxMode::Send; // the SEND FX runs
    CHECK(sh::silentReason(*p, 0, 3).empty());
    p->scenes[0].routing.fxMode = model::FxMode::Master; // the SEND FX is disabled
    CHECK(sh::silentReason(*p, 0, 3) == sh::kFxModeMaster);
    CHECK(sh::silentReason(*p, 1, 3) == sh::kSendFxNone); // scene 2 keeps BOTH, but has no SEND FX
    p->scenes[0].routing.fxMode = model::FxMode::Both;

    p->scenes[0].sendFx.type = model::EffectType::Off;
    CHECK(sh::silentReason(*p, 0, 3) == sh::kSendFxNone);
    p->scenes[0].sendFx.type = model::EffectType::SendDelay;
    CHECK(sh::silentReason(*p, 0, 3).empty());

    p->settings.sendTrackVolume = 0; // the SEND return
    CHECK(sh::silentReason(*p, 0, 3) == sh::kReturnZero);
    p->settings.sendTrackVolume = 1;
    CHECK(sh::silentReason(*p, 0, 3).empty());

    track(*p, 3).volume = 0; // PRE (the default) taps before the fader: heard
    CHECK(sh::silentReason(*p, 0, 3).empty());
    track(*p, 3).send.postFader = true;
    CHECK(sh::silentReason(*p, 0, 3) == sh::kPostVolumeZero);
    CHECK(sh::silentReason(*p, 0, 4).empty()); // another track
    track(*p, 3).volume = 1;
    CHECK(sh::silentReason(*p, 0, 3).empty());
}

TEST_CASE("send hint: the monitor tells each change once, and again after a project opens", "[send-hint]")
{
    auto p = heard();
    sh::Monitor m;
    track(*p, 2).lfo.destination2 = "send.amount";
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0); // heard: nothing to say

    p->scenes[0].routing.fxMode = model::FxMode::Master;
    auto h = m.poll(*p, 0, 0, kHeld);
    CHECK(h.track == 2);
    CHECK(h.reason == sh::kFxModeMaster);
    CHECK(sh::message(h) == "Track 3 SEND mod silent: FX MODE is MASTER");
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0); // once

    p->scenes[0].sendFx.type = model::EffectType::Off; // still FX MODE MASTER first: no change
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
    p->scenes[0].routing.fxMode = model::FxMode::Both; // now the missing SEND FX: a change
    h = m.poll(*p, 0, 0, kHeld);
    CHECK(h.track == 2);
    CHECK(h.reason == sh::kSendFxNone);

    m.reset(); // a project opened in this state: told once more
    CHECK(m.poll(*p, 0, 0, kHeld).track == 2);
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);

    p->scenes[0].sendFx.type = model::EffectType::Reverb; // heard again: nothing, and the next silence is new
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
    track(*p, 2).lfo.destination2 = "";
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
    p->settings.sendTrackVolume = 0;
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0); // silent, but nothing targets SEND AMOUNT
    track(*p, 2).lfo.envelopeDestination = "send.amount";
    h = m.poll(*p, 0, 0, kHeld);
    CHECK(h.track == 2);
    CHECK(h.reason == sh::kReturnZero);

    // The strip's USER rows count for the selected track, or for every track with STRIP ACTS ON = ALL TRACKS.
    track(*p, 2).lfo.envelopeDestination = "";
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
    p->ribbon.user[0][0].target = "send.amount";
    h = m.poll(*p, 0, 11, kHeld);
    CHECK(h.track == 11);
    CHECK(m.poll(*p, 0, 11, kHeld).track < 0);
    h = m.poll(*p, 0, 11, kAll); // every other track is new: all told at once
    CHECK(h.track == 0);
    CHECK(h.tracks == (0xFFFFu & ~(1u << 11)));
    CHECK(sh::message(h) == "15 tracks SEND mod silent: SEND RETURN is 0");
    CHECK(m.poll(*p, 0, 11, kAll).track < 0); // not repeated
}

TEST_CASE("send hint: tracks that turn silent in one poll are told together", "[send-hint]")
{
    auto p = heard();
    sh::Monitor m;
    track(*p, 1).lfo.destination = "send.amount";
    track(*p, 4).lfo.envelopeDestination = "send.amount";
    track(*p, 6).lfo.destination2 = "send.amount";
    track(*p, 6).send.postFader = true;
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
    track(*p, 6).volume = 0;                              // track 7: POST tap, VOLUME 0 …
    p->scenes[0].routing.fxMode = model::FxMode::Master; // … and FX MODE first for all three
    auto h = m.poll(*p, 0, 0, kHeld);
    CHECK(h.track == 1);
    CHECK(h.tracks == (1u << 1 | 1u << 4 | 1u << 6));
    CHECK(sh::message(h) == "3 tracks SEND mod silent: FX MODE is MASTER");
    p->scenes[0].routing.fxMode = model::FxMode::Both;
    h = m.poll(*p, 0, 0, kHeld); // FX MODE back: track 7 is still silent, for its own reason
    CHECK(h.track == 6);
    CHECK(h.tracks == 1u << 6);
    CHECK(h.reason == sh::kPostVolumeZero);

    p->scenes[0].routing.fxMode = model::FxMode::Master;
    track(*p, 6).send.postFader = false;
    track(*p, 6).volume = 100;
    h = m.poll(*p, 0, 0, kHeld); // all three again (track 7 changes reason)
    CHECK(h.tracks == (1u << 1 | 1u << 4 | 1u << 6));
    CHECK(h.reason == sh::kFxModeMaster);
    CHECK(m.poll(*p, 0, 0, kHeld).track < 0);
}

TEST_CASE("send hint: every message stays short", "[send-hint]")
{
    for (const auto reason : sh::kReasons)
    {
        CHECK(sh::message({15, reason}).size() <= 45); // the toast's width: the snapshot test measures it
        CHECK(sh::message({0, reason, 0xFFFF}).size() <= 45);
    }
}
