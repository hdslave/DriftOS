// The touch strip in the engine (RIB-001…007/010, FX-095; ported from v1 engine/ribbon/RibbonEngine): the four
// modes PITCH → REPEAT → USER1 → USER2, HOLD, the pad rule and the LED mask, on the audio thread, inside the block:
//
//   step 1   setMode / setHold / setItem / setPitchRange / setApplyTo / setPitchMode   typed setters
//            (panel, project settings, preferences)
//            onStrip(position, contact), onPadPressure(pad, pressure, pads), onPitchBend(track, value14)
//                                        the strip stream (the platform's strip reader through the bridge)
//   step 6   collect(ctx, router)        REPEAT hits for the held pads → the router, before it sorts the block
//            observe(events, pads)       after the router: the held pads (On / Off from pads), the selected track
//            publish(matrix)             before ModMatrix::applyBlock: PITCH = ModSource::Ribbon Offset on
//                                        playback.pitch, USER items = Override on their targets, of the target tracks;
//                                        incoming pitch bend (PITCH mode only, RIB-007) = ModSource::PitchBend Offset
//
// Laws (model/RibbonLaw.h): PITCH BIPOLAR centre 64 = 0, linear to bottomCent / topCent (−200 / +200, RIB-002);
// UP bottom 0, linear to topCent; REPEAT has four, six or eight rate zones; USER value = bottom +
// (top − bottom) · position / 127 (RIB-004).
//
// Targets (our choices where the spec is silent):
//   - The strip acts while a pad is held (RIB-010); touching first and pressing a pad later applies too. A held pad =
//     a pad press the router routed to a track (PLAY / TRACK: its track, SLICE / SCALE: the selected track).
//     With the preference ribbon.applyTo = SELECTED / ALL, PITCH and USER act on
//     the selected track / every track without a held pad.
//   - Release (no HOLD) springs back: the ribbon's contributions are cleared, the destinations return to their base
//     (stored or locked) value. A pad released while the strip is touched releases its track the same way.
//   - HOLD (RIB-005): the last value stays after the strip is released; the tracks that received it under HOLD keep
//     it even when their pads are released, and pads pressed later receive it too. HOLD off releases everything; a
//     MODE change cancels HOLD (and the UI turns the HOLD lamp off).
//   - REPEAT repeats the held pads (RIB-003, preserving pressure, scale semitones, and slice locks). HOLD keeps
//     the rate available for later pad presses. STRIP ACTS ON sets the fallback target when no pad is held. The
//     REPEAT PRIORITY setting can give that scope precedence over held pads. Running:
//     hits on the pattern's grid (k · interval from the pass start, every pass start a grid line: odd lengths,
//     CONTINUE switches; the sequencer's frame rounding); stopped: free-running from the moment REPEAT became active
//     (first hit one interval later; the pad hit itself is the first note). A rate change applies from the last hit.
//     A pad newly held skips repeats within half an interval of its own hit (no flam).
//   - Running with REPEAT engaged (touched or latched), a pad press is quantised (quantizePadHits): it does not sound
//     itself, its first note is the next grid line after where the press was heard — or the line just before it when
//     the press was heard at most kLateMs (≤ 1/4 interval) late, or a line the render had already passed: that note
//     plays at once and is recorded on its line. A press lifted before its line still plays that one note.
//     The first note keeps the strike's velocity. Each later repeat takes the current pressure of the pad whose press
//     it replays (pressure 0 → 1), or the strike's velocity until a pressure arrives (RIB-003); with REPEAT VELOCITY
//     FIXED every repeat keeps the strike's velocity (through PAD CURVE, so FIXED there plays one level). TRACK SETTING
//     VELOCITY OFF still plays them at the track's fixed level (the amp envelope / MidiStage::pluginPlay).
//     On a GATE or TOGGLE track lifting the pad ends the last repeat, as it ends a plain press. A press lifted before
//     its line plays for one repeat there. On ONE SHOT tracks the last repeat rings out.
//     Plug-in SCALE pads repeat independently. Other tracks replay their last pad hit, including its pitch or
//     slice. With REC armed the sequencer records the repeats (RIB-008, ours).
//
// Real-time: fixed arrays, no allocation, no locks, no virtual call; publish() touches the matrix only when the
// strip's output changed.
#pragma once

#include "engine/BlockContext.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/PressureFollow.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/TrackSettings.h"
#include "engine/seq/PatternGrid.h"
#include "model/Enums.h"
#include "model/RibbonLaw.h"
#include "params/MidiFxTarget.h"

#include <array>
#include <bit>
#include <cstdint>
#include <span>

namespace engine::mod
{
using RibbonMode = model::ribbon::Mode;
using RibbonApplyTo = model::ribbon::ApplyTo;
using RibbonPitchMode = model::ribbon::PitchMode;

struct RibbonItem
{
    params::ParamId target = kNoDest; // kNoDest = empty slot
    float bottom01 = 0.0f, top01 = 1.0f;
    params::midifx::Target fx{};
    int curve = 0, smoothMs = 0;
    friend bool operator==(const RibbonItem&, const RibbonItem&) = default;
};

struct RibbonBank
{
    model::touch::Arp arp = model::touch::defaults;
    std::array<RibbonItem, model::kRibbonItems> items{};
    int arpRoot = 0;
    bool arpLinkPads = false;
};

class Ribbon
{
public:
    using Mode = RibbonMode;
    using ApplyTo = RibbonApplyTo;
    using PitchMode = RibbonPitchMode;
    using RepeatZones = model::ribbon::RepeatZones;
    using RepeatPriority = model::ribbon::RepeatPriority;
    using UserItem = RibbonItem;
    // One grid line at most per block. SCALE can put all physical pads on one plug-in track.
    static constexpr int kMaxHits = kTracks + base::kPads;
    static_assert(kMaxHits <= 32);
    static constexpr int kMaxOut = 1 + model::ribbon::kUserItems; // per track: the pitch offset or 8 USER items

    // ---- message thread (engine set-up) ----
    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    void onStrip(int position, bool contact) noexcept;
    // A pad's pressure, routed like a press (NoteRouter): PLAY / TRACK = the pad's track, SLICE / SCALE = the selected
    // track, MUTE = none.
    void onPadPressure(int pad, int pressure, const notes::PadState& pads) noexcept;
    void onPressure(int track, int pressure) noexcept;
    void onPitchBend(int track, int value14) noexcept; // RIB-007, MID-032; 8192 = centre
    void setMode(Mode) noexcept;                        // a change cancels HOLD (RIB-005)
    void setHold(bool) noexcept;
    void setApplyTo(ApplyTo) noexcept;
    void setPitchMode(PitchMode m) noexcept
    {
        if (m == pitchMode_)
            return;
        pitchMode_ = m;
        changed();
    }
    PitchMode pitchMode() const noexcept { return pitchMode_; }
    void setSelectedTrack(int track) noexcept { selected_ = static_cast<std::uint8_t>(track & (kTracks - 1)); }
    void setRepeatZones(RepeatZones zones) noexcept { repeatZones_ = zones; }
    void setRepeatPriority(RepeatPriority priority) noexcept { repeatPriority_ = priority; }
    // REPEAT VELOCITY (UTILITY; ControlId::RibbonRepeatVelocity): false = PRESSURE (the default), each later repeat
    // takes the replayed press's current pressure; true = FIXED, every repeat plays at the press's strike velocity.
    void setRepeatFixedVelocity(bool fixed) noexcept { repeatFixedVelocity_ = fixed; }
    bool repeatFixedVelocity() const noexcept { return repeatFixedVelocity_; }
    // The tracks whose pads sound until they are lifted (NoteRouter::gatedTracks): their repeats end with the pad.
    void setGatedTracks(std::uint16_t tracks) noexcept { gatedTracks_ = tracks; }
    void setPitchRange(int bottomCents, int topCents) noexcept;
    void setItem(int set, int item, const UserItem&) noexcept;
    void setBank(int set, const RibbonBank& bank) noexcept;
    int userBank() const noexcept { return mode_ == Mode::User1 ? 0 : mode_ == Mode::User2 ? 1 : -1; }
    const model::touch::Arp& arp() const noexcept { return arp_[mode_ == Mode::User2 ? 1 : 0]; }
    int arpRoot() const noexcept { return arpRoot_[mode_ == Mode::User2 ? 1 : 0]; }
    bool arpLinkPads() const noexcept { return arpLinkPads_[mode_ == Mode::User2 ? 1 : 0]; }
    bool arpArmed() const noexcept { return userBank() >= 0 && arp()[model::touch::Enabled]; }
    void advanceUser() noexcept;
    float mapped(int i) const noexcept { return mapped_[static_cast<std::size_t>(i)]; }
    void cancelPerformance() noexcept;
    std::uint32_t gesture() const noexcept { return gesture_; }
    bool mapFx(int track, int slot, params::midifx::Type type, params::midifx::Values& values) const noexcept;
    // The AT MAPPINGS of the enabled tracks (ModSource::AftertouchMappings): pressure 0–127 per track with the
    // places' built-in fade, or the followed pressure 0–1 (PressureFollow::held) with the AT ATTACK / RELEASE times.
    void publishPadMappings(ModMatrix&, std::span<const std::uint8_t> pressure, std::uint16_t enabled) noexcept;
    void publishPadMappings(ModMatrix&, std::span<const float> pressure, std::uint16_t enabled,
                            const PadMappingTimes& times) noexcept;

    // Step 5's timing (BlockBuffers::timing; the current pattern's pass length in quarters): the grid REPEAT follows
    // while running. Never called (tests): the plain PPQ grid from 0.
    void setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept;
    // Step 6, before collect: with REPEAT engaged and the transport running, takes REPEAT-targeted pad presses out
    // of the router (Router: NoteRouter's takePending). Each first note becomes its track's next grid hit.
    template <class Router>
    void quantizePadHits(const BlockContext& ctx, Router& router) noexcept
    {
        if (! quantizing(ctx))
            return;
        router.takePending([&](const notes::NoteEvent& e) {
            if (e.source != notes::NoteSource::Pad || e.kind != notes::NoteKind::On || e.track >= kTracks)
                return false;
            const auto pressed = static_cast<std::uint16_t>(1u << e.track);
            if ((repeatTargets(static_cast<std::uint16_t>(held_ | pressed)) & pressed) == 0)
                return false;
            deferPress(ctx, e);
            return true;
        });
    }
    // Step 6, before the router: this block's REPEAT hits (frame-accurate), at most kMaxHits; returns the count.
    void stopRepeats() noexcept;
    // The voices with a repeat running or a late press to play (a bit each), which most blocks have none of.
    std::uint32_t repeatsDue(const BlockContext&, std::span<const notes::NoteEvent> pending) noexcept;
    int collectHits(const BlockContext&, std::uint32_t due, std::span<notes::NoteEvent, kMaxHits> out,
                    std::span<const notes::NoteEvent> pending) noexcept;
    template <class Sink> // NoteRouter (push(const NoteEvent&) → bool) or a test sink
    void collect(const BlockContext& ctx, Sink& sink, std::span<const notes::NoteEvent> pending = {}) noexcept
    {
        const auto due = repeatsDue(ctx, pending);
        if (due == 0 && sounding_ == 0)
            return; // before the hits: they take two kilobytes to set up
        std::array<notes::NoteEvent, kMaxHits> hits;
        const int n = due != 0 ? collectHits(ctx, due, hits, pending) : 0;
        // End each previous plug-in or gated strike before its replacement. If the router fills up,
        // retry the release next block and never overwrite the note ID that still needs it.
        if (sounding_ != 0)
        {
            const auto ends = padReleases(pending, {hits.data(), static_cast<std::size_t>(n)});
            for (auto mask = ends; mask; mask &= mask - 1)
            {
                const auto voice = static_cast<std::size_t>(std::countr_zero(mask));
                const auto& gate = gates_[voice];
                notes::NoteEvent off {};
                off.track = gate.track;
                off.kind = notes::NoteKind::Off;
                off.source = notes::NoteSource::Repeat;
                off.noteId = gate.id;
                off.semitones = gate.semitones;
                off.frame = gate.end;
                if (sink.push(off))
                    sounding_ &= ~(1u << voice);
            }
        }
        for (int i = 0; i < n; ++i)
        {
            const auto& hit = hits[static_cast<std::size_t>(i)];
            if ((hit.pad >= 0 && (sounding_ >> voiceOf(hit) & 1u) != 0) || ! sink.push(hit))
                ++dropped_;
        }
    }
    // Step 6, after the router: the block's applied events (held pads) and the pad state (selected track).
    void observe(std::span<const notes::NoteEvent> events, const notes::PadState& pads) noexcept;
    // Before ModMatrix::applyBlock: the changes of the strip's contributions (set / clear of the Ribbon and PitchBend
    // sources). Matrix = ModMatrix (or a test double with the same set / clear signatures).
    template <class Matrix>
    void publish(Matrix& matrix) noexcept;

    // ---- inspection (audio thread; tests, benches, the LED mask for a LampSink) ----
    Mode mode() const noexcept { return mode_; }
    bool hold() const noexcept { return hold_; }
    bool contact() const noexcept { return contact_; }
    int position() const noexcept { return position_; }
    int effectivePosition() const noexcept; // touched, or latched under HOLD; −1 = none
    std::uint16_t heldTracks() const noexcept { return held_; }
    std::uint16_t targetTracks() const noexcept { return targets_; } // PITCH / USER act on these
    std::uint8_t ledMask() const noexcept;                            // RIB-006 (model::ribbon::ledMask)
    bool repeating() const noexcept { return repeatActive_; }
    RepeatPriority repeatPriority() const noexcept { return repeatPriority_; }
    double repeatIntervalFrames(double bpm) const noexcept; // the current zone's interval (0 = not REPEAT)
    float pitchCents() const noexcept;                       // the PITCH law at the effective position
    const UserItem& item(int set, int item) const noexcept
    {
        return items_[static_cast<std::size_t>(set == model::kAftertouchMappings ? set : (set & 1))][static_cast<std::size_t>(item & (model::ribbon::kUserItems - 1))];
    }
    std::uint64_t droppedHits() const noexcept { return dropped_; }
    std::uint64_t matrixRefusals() const noexcept { return refused_; } // set() refused (no free destination slot)
    // Track exchange (Engine::exchangeTracks, current scene): what the strip holds per track (held pads, pressure,
    // repeats, deferred presses, the slice a repeat carries, published contributions and bends) follows tracks a and
    // b. The selected track stays (the surface sends it).
    void exchangeTracks(int a, int b) noexcept;

    // ---- SCRATCH mode ----
    bool scratchActive() const noexcept { return mode_ == Mode::Scratch && effectivePosition() >= 0; }
    float scratchPos01() const noexcept
    {
        const int p = effectivePosition();
        return p >= 0 ? static_cast<float>(p) / 127.0f : 0.0f;
    }
    bool scratchContact() const noexcept { return contact_; }
    bool scratchHold() const noexcept { return hold_; }
    void cancelScratchTouch() noexcept; // another strip owner takes contact and clears any latched scratch
    std::uint16_t scratchTargets() const noexcept { return mode_ == Mode::Scratch ? targets_ : 0; }
    void setScratchLaw(bool direct) noexcept { scratchDirect_ = direct; }
    bool scratchDirect() const noexcept { return scratchDirect_; }
    // USER2 XY FX: in USER2 the strip plays the current XY FX instead of the USER2 items (EngineBridge routes it).
    void setUser2Xy(bool on) noexcept { user2Xy_ = on; }
    bool user2Xy() const noexcept { return user2Xy_; }

private:
    struct Out
    {
        params::ParamId dest = kNoDest;
        float value = 0.0f;
        bool override = false;
    };
    // The wanted contributions of every target track (≤ kMaxOut), from mode / position / items.
    int wanted(std::array<Out, kMaxOut>& out) const noexcept;
    std::uint16_t repeatTargets(std::uint16_t held) const noexcept;
    double repeatQuartersAt(int position) const noexcept;
    void changed() noexcept { dirty_ = true; }
    bool quantizing(const BlockContext&) const noexcept;
    void deferPress(const BlockContext&, const notes::NoteEvent&) noexcept;
    double gridAfter(double ppq, double quarters) const noexcept;  // the first grid line ≥ ppq
    double gridBefore(double ppq, double quarters) const noexcept; // the last grid line ≤ ppq
    void releaseAll() noexcept; // HOLD off / mode change: nothing latched, nothing sticky

    static constexpr params::ParamId pitchId_ = params::ParamId::PlaybackPitch;
    double sampleRate_ = base::kEngineRate;

    std::array<model::touch::Arp, 2> arp_{model::touch::defaults, model::touch::defaults};
    std::array<int, model::kRibbonUserSets> arpRoot_{};
    std::array<bool, model::kRibbonUserSets> arpLinkPads_{};
    std::array<float, model::kRibbonItems> mapped_{};
    int smoothingBank_ = -1;
    bool blocked_ = false;
    std::uint32_t gesture_ = 0;
    Mode mode_ = Mode::Pitch;
    ApplyTo applyTo_ = ApplyTo::HeldPads;
    PitchMode pitchMode_ = PitchMode::Bipolar;
    RepeatZones repeatZones_ = RepeatZones::Four;
    RepeatPriority repeatPriority_ = RepeatPriority::HeldFirst;
    bool repeatFixedVelocity_ = false; // REPEAT VELOCITY FIXED
    bool hold_ = false, contact_ = false, latched_ = false, scratchDirect_ = false, user2Xy_ = false;
    int position_ = model::ribbon::kCentre, latchedPosition_ = model::ribbon::kCentre;
    int bottomCents_ = -200, topCents_ = 200;
    std::array<std::array<UserItem, model::ribbon::kUserItems>, model::ribbon::kUserSets + 1> items_ {};
    std::uint16_t padMappingsPublished_ = 0;
    std::array<float, kTracks> padMappingLevel_ {};
    // Per track and place (a place fades over its own RELEASE).
    std::array<std::array<float, model::ribbon::kUserItems>, kTracks> padMappingWeight_ {};
    float padMappingReleaseStep_ = static_cast<float>(kBlockFrames / (kAutoPlaceRelease * base::kEngineRate));
    bool padMappingsChanged_ = false;

    // The low bits of a repeat mask name tracks. The high bits name individual plug-in
    // SCALE pads. A pad keeps the route it had at the press until the matching lift.
    struct RepeatNote
    {
        double pressFrame = -1e9, catchUpPpq = 0.0;
        double tapEnd = 0.0; // gated tracks: where the one note of a press lifted before its line ends
        std::int8_t pad = -1;
        std::int32_t pressId = notes::kNoNote;
        std::uint8_t track = 0, velocity = 0;
        std::int8_t semitones = 0, absoluteNote = -1;
        std::int16_t pressure = -1;
        bool toStep = false;
    };
    double blockStart_ = 0.0; // running sample count, including stopped transport
    std::array<RepeatNote, kMaxHits> notes_ {};
    std::array<std::uint8_t, kTracks> heldCount_ {};
    std::uint32_t heldPads_ = 0; // high bits only
    std::size_t rememberPress(const notes::NoteEvent&) noexcept;
    std::uint32_t repeatVoices(std::uint16_t tracks) const noexcept;

    struct PadGate
    {
        std::int32_t id = notes::kNoNote;
        std::uint8_t track = 0;
        std::int8_t semitones = 0, pad = -1;
        std::uint8_t end = kBlockFrames;
    };
    // The voice (as notes_) of a repeat with a pad: a gated track's own, which another track can share the pad with.
    int voiceOf(const notes::NoteEvent& repeat) const noexcept
    {
        return (gatedTracks_ >> repeat.track & 1u) != 0 ? repeat.track : kTracks + repeat.pad;
    }
    std::array<PadGate, kMaxHits> gates_ {};
    std::uint32_t sounding_ = 0;
    std::uint32_t padReleases(std::span<const notes::NoteEvent> pending,
                              std::span<const notes::NoteEvent> hits) noexcept;
    std::uint32_t activeVoices_ = 0;
    std::uint16_t gatedTracks_ = 0;

    std::uint16_t held_ = 0, sticky_ = 0, targets_ = 0;
    std::uint8_t selected_ = 0;

    // REPEAT.
    std::uint32_t stoppedRepeats_ = 0; // held pads silenced by STOP, until a fresh pad or strip press
    bool repeatActive_ = false;
    double phase_ = 0.0; // frames since the last repeat hit (or since REPEAT became active)
    std::uint64_t dropped_ = 0;
    seq::PatternCursor grid_;           // this block's pattern, the previous block's (before a boundary)
    double lastQuarters_ = 1.0;         // the rate of the last engaged block (a deferred press after the release)
    std::uint32_t deferred_ = 0;        // quantised presses whose first note is still to come
    std::uint32_t catchUp_ = 0;         // …on a line before this block: they play at once
    // The SLICE pad's slice of a quantised press (its lock bank lasts two blocks): the track's repeats carry it.
    static constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);
    std::array<std::array<float, model::kLockSlotCount>, kTracks> sliceValues_ {};
    std::array<notes::LockSet, kTracks> sliceLock_ {};
    std::uint16_t sliceMask_ = 0;

    // Published contributions (publish's diff).
    std::array<std::array<Out, kMaxOut>, kTracks> pub_ {};
    std::array<std::uint8_t, kTracks> pubCount_ {};
    std::uint16_t pubMask_ = 0, retry_ = 0;
    std::array<float, kTracks> bend_ {}, bendPub_ {}; // pitch bend offsets (normalised) wanted / published
    std::uint16_t bendMask_ = 0, bendPubMask_ = 0;
    bool dirty_ = true, bendDirty_ = false;
    std::uint64_t refused_ = 0;
};

template <class Matrix>
void Ribbon::publish(Matrix& matrix) noexcept
{
    if (dirty_ || retry_ != 0)
    {
        std::uint16_t retry = 0;
        std::array<Out, kMaxOut> want; // the same for every target track
        const int wantN = targets_ != 0 ? wanted(want) : 0;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const bool inTargets = (targets_ & bit) != 0, again = (retry_ & bit) != 0;
            if (! inTargets && ! (pubMask_ & bit))
                continue;
            const int n = inTargets ? wantN : 0;
            auto& pub = pub_[static_cast<std::size_t>(t)];
            const int had = pubCount_[static_cast<std::size_t>(t)];
            bool sameDests = had == n; // the usual case: the finger moved, the destinations did not
            for (int i = 0; i < n && sameDests; ++i)
                sameDests = pub[static_cast<std::size_t>(i)].dest == want[static_cast<std::size_t>(i)].dest;
            if (! sameDests)
                for (int i = 0; i < had; ++i) // released destinations
                {
                    bool kept = false;
                    for (int j = 0; j < n && ! kept; ++j)
                        kept = want[static_cast<std::size_t>(j)].dest == pub[static_cast<std::size_t>(i)].dest;
                    if (! kept)
                        matrix.clear(t, pub[static_cast<std::size_t>(i)].dest, ModSource::Ribbon);
                }
            for (int j = 0; j < n; ++j)
            {
                const Out& w = want[static_cast<std::size_t>(j)];
                bool same = false;
                if (sameDests)
                    same = pub[static_cast<std::size_t>(j)].value == w.value && pub[static_cast<std::size_t>(j)].override == w.override;
                else
                    for (int i = 0; i < had && ! same; ++i)
                        same = pub[static_cast<std::size_t>(i)].dest == w.dest && pub[static_cast<std::size_t>(i)].value == w.value
                               && pub[static_cast<std::size_t>(i)].override == w.override;
                if ((! same || again)
                    && ! matrix.set(t, w.dest, ModSource::Ribbon, w.override ? ModKind::Override : ModKind::Offset, w.value))
                {
                    ++refused_;
                    retry = static_cast<std::uint16_t>(retry | bit);
                }
                pub[static_cast<std::size_t>(j)] = w;
            }
            pubCount_[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(n);
            pubMask_ = static_cast<std::uint16_t>(n > 0 ? (pubMask_ | bit) : (pubMask_ & ~bit));
        }
        retry_ = retry;
        dirty_ = false;
    }
    if (bendDirty_)
    {
        bendDirty_ = false;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const bool want = (bendMask_ & bit) != 0, had = (bendPubMask_ & bit) != 0;
            if (want && (! had || bendPub_[static_cast<std::size_t>(t)] != bend_[static_cast<std::size_t>(t)]))
            {
                if (matrix.set(t, pitchId_, ModSource::PitchBend, ModKind::Offset, bend_[static_cast<std::size_t>(t)]))
                {
                    bendPub_[static_cast<std::size_t>(t)] = bend_[static_cast<std::size_t>(t)];
                    bendPubMask_ = static_cast<std::uint16_t>(bendPubMask_ | bit);
                }
                else
                {
                    ++refused_;
                    bendDirty_ = true; // retried next block
                }
            }
            else if (! want && had)
            {
                matrix.clear(t, pitchId_, ModSource::PitchBend);
                bendPubMask_ = static_cast<std::uint16_t>(bendPubMask_ & ~bit);
            }
        }
    }
}
} // namespace engine::mod
