// MidiStage, step 3: the receive side (Appendix A.3; ported from v1 PR #13 engine/midi/MidiEngine::processIn).
#include "engine/Engine.h"
#include "engine/bridge/ParamApply.h"
#include "engine/midi_rt/MidiStage.h"

#include <algorithm>
#include <cmath>

namespace engine::midi_rt
{
namespace
{
constexpr int kTrackNotes = base::kTracks; // notes 0–15 trigger tracks 1–16 (any channel)
constexpr int kPitchedLow = 24, kPitchedHigh = 72, kPitchedRoot = 48;
constexpr int kKeyboardRoot = 60;          // MIDI / AS-1 tracks: the key that plays the track's NOTE (as NoteRouter)
constexpr int kMasterTempoRange = 12;      // M.TMP clamps ±12
constexpr int kCcScene = 0, kCcPattern = 32, kCcAllNotesOff = 123, kCcAllSoundOff = 120;
constexpr int kFxCcFirst[] = {46, 63, 110}; // each insert's knobs 1–6
static_assert(std::size(kFxCcFirst) == base::kLegacyInsertsPerTrack);
inline int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
// A CC whose last value is all that matters (a wheel, a fader). Not the ones whose every message counts, in order:
// bank select (0, 32), data entry and RPN / NRPN (6, 38, 96–101), the switches (64–69: a lift, then a press,
// releases what was sustained) and the channel mode messages (120–127).
constexpr bool continuousCc(int cc) noexcept
{
    const bool dataEntry = cc == 6 || cc == 38; // lint-ok: MIDI CC 6 / 38 (DATA ENTRY), not a knob count
    const bool ordered = cc == 0 || cc == 32 || dataEntry || (cc >= 64 && cc <= 69) || (cc >= 96 && cc <= 101);
    return ! ordered && cc < 120;
}
} // namespace

void MidiStage::event(int kind, int track, int scene, int value, float amount) noexcept
{
    if (engine_ == nullptr)
        return;
    EngineEvent e;
    e.kind = static_cast<EngineEvent::Kind>(kind);
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(scene);
    e.value = static_cast<std::int16_t>(value);
    e.amount = amount;
    engine_->events().pushEvent(e);
}

bool MidiStage::trackIs(int track, bool sampleOnly) const noexcept
{
    if (engine_ == nullptr)
        return true;
    const int scene = engine_->router().scene();
    // A frozen PLUGIN track plays its print as a SAMPLE track, but MIDI IN leaves it alone: its channel stays the
    // plug-in's (pluginInput), and the plug-in hears nothing until UNFREEZE.
    if (engine_->playback(scene, track).printed)
        return false;
    const auto type = engine_->router().settings(scene, track).type;
    return type == model::TrackType::Sample ||
           (! sampleOnly && (type == model::TrackType::Thru || type == model::TrackType::Deck));
}

void MidiStage::processIn(const BlockContext& ctx) noexcept
{
    blockStart_ = static_cast<std::int64_t>(ctx.blockIndex) * kBlockFrames;
    updateFollowing();
    auto* tr = engine_ != nullptr ? &engine_->transport() : nullptr;
    // IN START/STOP disabled: the unit starts itself; stopped, its next start places the clock afresh (adopted onto
    // the tick grid where it starts).
    if (following_ && ! in_[static_cast<std::size_t>(Enable::StartStop)] && pendingStart_ == Pending::None &&
        tr != nullptr && ! tr->playing() && ! tr->preCount())
        follower_.clearPosition(false);
    if (const auto seq = hub_.gridSeq(); seq != gridSeq_)
    {
        gridSeq_ = seq; // a new PRO DJ LINK beat / tempo (sync/ProDjLink)
        grid_ = hub_.grid();
    }
    if (const auto seq = hub_.audioGridSeq(); seq != audioGridSeq_)
    {
        audioGridSeq_ = seq; // a new beat / tempo of the audio input (app/AudioBeatSync)
        audioGrid_ = hub_.audioGrid();
    }
    if (const auto seq = hub_.linkGridSeq(); seq != linkGridSeq_)
    {
        linkGridSeq_ = seq;
        linkGrid_ = hub_.linkGrid();
    }
    if (engine_ != nullptr)
        retryOwed(); // what ends sound on a PLUGIN track and the last block was too full for
    const TimeAnchor& anchor = clock_.anchor(); // an echo of what we sent: due the output lead + input latency later
    echo_.beginBlock(std::llround(static_cast<double>(anchor.leadNs) / anchor.nsPerFrame) + inputLatency());
    queue_.collect(hub_, clock_, blockStart_, inputLatency());
    if (engine_ != nullptr)
    {
        // A key plays at its arrival + the input latency (rendered), and the player pressed it while hearing the frame
        // the output lead before its arrival: a recording places it that far back, as Engine::heardOffset places a
        // pad. No device clock (tests, offline renders): no compensation, as for pads.
        const bool real = ! clock_.synthetic() && anchor.valid && anchor.nsPerFrame > 0.0;
        const long long lead = real ? std::llround(static_cast<double>(anchor.leadNs) / anchor.nsPerFrame) : 0;
        const long long back = real ? inputLatency() + lead : 0;
        engine_->router().setMidiRecordFrames(
            static_cast<std::int32_t>(-std::min<long long>(back, engine::Engine::kMaxHeardLag)));
    }
    {
        // A followed clock's tick is placed at its arrival + the input latency, and what is rendered is heard the
        // device's output lead later (the anchor's lead less the analog filter loop's syncLead_, applied on its own):
        // correct() reads the clock that far ahead. No device clock (tests, offline renders): none, as for pads.
        // Only a followed MIDI clock (DIN / USB): the grids (PRO DJ LINK, Link, audio input) place their beat in heard
        // time already, and INTERNAL follows nothing.
        const bool real = following_ && ! clock_.synthetic() && anchor.valid && anchor.nsPerFrame > 0.0;
        const double device = real ? static_cast<double>(anchor.leadNs) / anchor.nsPerFrame - syncLead_ : 0.0;
        followLead_ = real ? std::clamp(device + inputLatency(), 0.0, static_cast<double>(Engine::kMaxHeardLag)) : 0.0;
    }
    // Release only the old input's keys, including notes mirrored to other outputs. A new reader may
    // already have supplied events in this block. Their generation distinguishes them from the old ones.
    for (int p = 0; p < kMaxPorts; ++p)
    {
        auto& seen = generation_[static_cast<std::size_t>(p)];
        const auto generation = hub_.generation(p);
        if (seen != generation)
        {
            seen = generation;
            changedPorts_ |= 1u << p;
            if (following_ && p == syncPort())
            {
                pendingStart_ = Pending::None;
                earlyStart_ = positionJump_ = catchUp_ = false;
                resumePpq_ = -1.0;
                master_ = Master::Unknown;
                follower_.clearPosition(); // keep the tempo and normal clock-loss policy
            }
            for (int t = 0; t < base::kTracks; ++t)
                releaseMidiInput(t, p);
        }
    }
    for (const DueEvent* d = queue_.begin(); d != queue_.end(); ++d)
    {
        const auto& e = d->event;
        if (e.generation != static_cast<std::uint16_t>(generation_[e.port & (kMaxPorts - 1)]))
        {
            // Keep scheduled controller moves, but old keys, pedal and transport cannot own the new port.
            if ((e.bytes[0] & 0xF0) != 0xB0 || ! continuousCc(e.bytes[1]))
                continue;
        }
        handle(*d);
    }
    startEarly();
    if (following_)
    {
        follower_.updateDisplay(blockStart_);
        const auto shown = static_cast<float>(follower_.displayTempo());
        if (shown != shownTempo_)
        {
            shownTempo_ = shown;
            event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, shown);
        }
        if (follower_.ticks() > 0 && follower_.lost(blockStart_) && ! lostHandled_)
        {
            lostHandled_ = true;       // SYN-013: keep the last tempo (default) or stop
            master_ = Master::Unknown; // whatever comes back is told by its own Start / Continue / Stop
            if (clockLoss_ == ClockLoss::Stop && tr != nullptr && tr->playing())
                tr->command(TransportCmd {TransportCmd::Stop, 1.0});
        }
    }
    else if (followingGrid())
    {
        // The grid's tempo to 0.1, with a little hysteresis (the audio input's measured tempo wobbles in the
        // hundredths); a lost grid keeps showing the tempo the transport keeps.
        const BeatGrid& g = activeGrid();
        if (g.valid && g.bpm > 0.0 && std::fabs(g.bpm - static_cast<double>(shownTempo_)) > 0.07)
        {
            shownTempo_ = static_cast<float>(std::round(g.bpm * 10.0) / 10.0);
            event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, shownTempo_);
        }
    }
}

void MidiStage::handle(const DueEvent& d) noexcept
{
    const MidiInEvent& e = d.event;
    const auto port = static_cast<std::size_t>(e.port & (kMaxPorts - 1));
    if (blockStart_ - activityAt_[port] >= static_cast<std::int64_t>(kActivityS * sampleRate_))
    {
        activityAt_[port] = blockStart_;
        event(static_cast<int>(EngineEvent::Kind::MidiActivity), e.port, 0, 0, 0.0f);
    }
    if (e.bytes[0] < 0xF0)
        channelMessage(e, d.frame);
    else
        realtime(d);
}

void MidiStage::realtime(const DueEvent& d) noexcept
{
    const MidiInEvent& e = d.event;
    if (engine_ == nullptr)
        return;
    auto& tr = engine_->transport();
    const bool fromSync = ! following_ || e.port == syncPort();
    const bool startStop = in_[static_cast<std::size_t>(Enable::StartStop)];
    switch (e.bytes[0])
    {
        case 0xF8: // timing clock: only from the SYNC SOURCE port, with IN CLOCK
            if (! following_ || e.port != syncPort())
                return;
            if (earlyStart_)
                earlyStart_ = false; // the tick a Start / Continue began ahead of: it places the clock, nothing more
            else if (follower_.positionPending() && pendingStart_ == Pending::None && tr.playing())
            {
                // An SPP while playing. To where the clock is anyway (a DAW's loop or punch point on the running
                // position): nothing changes. Elsewhere the jump lands on its position (its step plays) and the
                // device's lead and the NUDGE offset are then steered in, as after a start.
                const bool same =
                    follower_.positionKnown() &&
                    std::fabs(follower_.pendingPosition() - (follower_.lastTickPpq() + 1.0 / base::kPpqn)) < 1e-9;
                if (! same)
                {
                    followLeadOn_ = nudgeOn_ = 0.0;
                    positionJump_ = true;
                }
            }
            follower_.onTick(d.exactFrame);
            ++ticksIn_;
            lostHandled_ = false;
            if (pendingStart_ != Pending::None)
            {
                // Start / Continue: the transport is at the start position on this tick — on the fitted line's time of
                // it once locked (where correct() measures the phase from: no steering transient), else its own frame.
                // A line that puts the tick before this block (a jittery clock) starts it at the block's start: never
                // past the start position, so step 1 plays and the clock out sends Start; correct() steers out the
                // rest (under a period of the jitter).
                double at = d.exactFrame - static_cast<double>(blockStart_);
                if (follower_.locked())
                    at = follower_.lastTickTime() - static_cast<double>(blockStart_);
                tr.transport().startAt(startPpq_, at < 0.0 ? 0.0 : at, follower_.tempo(),
                                       pendingStart_ == Pending::Continue);
                followLeadOn_ = nudgeOn_ = 0.0; // the device's lead and the NUDGE offset are then steered in
                catchUp_ = true;
                pendingStart_ = Pending::None;
                resumePpq_ = -1.0;
            }
            return;
        case 0xFA: // Start
            if (! startStop || ! fromSync)
                return;
            if (tr.playing() || tr.preCount())
                tr.command(TransportCmd {TransportCmd::Stop, 1.0});
            resumePpq_ = -1.0;
            master_ = Master::Playing;
            earlyStart_ = positionJump_ = catchUp_ = false;
            if (following_)
            {
                follower_.setNextTickPosition(0.0); // the next tick is beat 0
                startPpq_ = 0.0;
                pendingStart_ = Pending::Start;
            }
            else
                tr.command(TransportCmd {TransportCmd::Play, 0.0});
            return;
        case 0xFB: // Continue
            if (! startStop || ! fromSync)
                return;
            if (following_)
            {
                // The next tick is where the clock stopped (or the SPP received since), else an SPP with no tick since,
                // else where the running clock is, else where the transport is.
                startPpq_ = resumePpq_ >= 0.0             ? resumePpq_
                            : follower_.positionPending() ? follower_.pendingPosition()
                            : follower_.positionKnown()   ? follower_.lastTickPpq() + 1.0 / base::kPpqn
                                                          : tr.ppq();
                resumePpq_ = -1.0;
                follower_.setNextTickPosition(startPpq_);
                pendingStart_ = Pending::Continue;
                earlyStart_ = positionJump_ = catchUp_ = false;
            }
            else
                tr.command(TransportCmd {TransportCmd::Continue, 0.0});
            master_ = Master::Playing;
            return;
        case 0xFC: // Stop: pause (a Continue resumes here, a Start restarts from 0)
            if (! startStop || ! fromSync)
                return;
            // The clock's song position: a Start / Continue not begun yet; else an SPP with no tick since; else, when
            // the master had already said Stop, the cue it sent since (its stopped clock's ticks are not song
            // progress); else the ticks it sent (counted on while the unit was stopped by its own STOP: the master's
            // clock ran on).
            if (following_ && pendingStart_ != Pending::None)
                resumePpq_ = startPpq_;
            else if (following_ && follower_.positionPending())
                resumePpq_ = follower_.pendingPosition();
            else if (following_ && follower_.positionKnown() && ! (master_ == Master::Stopped && resumePpq_ >= 0.0))
                resumePpq_ = follower_.lastTickPpq() + 1.0 / base::kPpqn;
            master_ = Master::Stopped;
            if (following_ && tr.playing() && pendingStart_ == Pending::None)
            {
                // The render heard on the master's Stop was the device's lead before it: the clock out's Stop goes
                // there, and the port drops the ticks rendered past it (the master never sent them).
                const double heard = d.exactFrame - syncLead_ - followLeadOn_;
                stopBack_ = static_cast<int>(std::clamp(std::floor(static_cast<double>(blockStart_) - heard), 0.0,
                                                        static_cast<double>(Engine::kMaxHeardLag)));
            }
            pendingStart_ = Pending::None;
            earlyStart_ = positionJump_ = catchUp_ = false;
            follower_.clearPosition();
            tr.command(TransportCmd {TransportCmd::Stop, 0.0});
            return;
        case 0xF2: // Song Position Pointer (sixteenths)
        {
            if (! in_[static_cast<std::size_t>(Enable::SongPosition)] || ! fromSync)
                return;
            const int pos16 = (e.bytes[1] & 127) | ((e.bytes[2] & 127) << 7);
            const double q = pos16 / 4.0;
            if (following_ && pendingStart_ != Pending::None)
            {
                // The first tick starts the transport and anchors the follower at the same position.
                startPpq_ = q;
                follower_.setNextTickPosition(q);
                return;
            }
            if (tr.playing() || tr.preCount())
            {
                // Honoured while playing (plan §9.3; v1 ignored it): the next tick is there, the correction jumps.
                if (following_)
                    follower_.setNextTickPosition(q);
                return;
            }
            if (following_ && master_ == Master::Playing)
            {
                // The unit stopped on its own while the master plays (a DAW loop): its count goes on from there, and a
                // later Stop / Continue resumes where the master is then.
                follower_.setNextTickPosition(q);
                return;
            }
            tr.command(TransportCmd {TransportCmd::Locate, q});
            resumePpq_ = q;
            follower_.setNextTickPosition(q);
            return;
        }
        default: return; // FE active sensing, FF reset, F1 / F3 / F6: not received
    }
}

void MidiStage::startEarly() noexcept
{
    // A Start / Continue on a running, locked clock: its tick is due on the fitted line, and the render heard on it is
    // the device's lead (and the sync lead) before. Started there, step 1 is heard on the master's beat instead of
    // being steered onto it. Too late for that (the Start came less than the lead before its tick): on the tick, as
    // before. The tick itself then only places the clock (earlyStart_).
    if (pendingStart_ == Pending::None || engine_ == nullptr || ! following_ || ! follower_.locked() ||
        follower_.lost(blockStart_) || ! (follower_.framesPerTick() > 0.0))
        return;
    const double at = follower_.lastTickTime() + follower_.framesPerTick() - syncLead_ - followLead_ -
                      static_cast<double>(blockStart_);
    if (at < 0.0 || at >= static_cast<double>(kBlockFrames))
        return;
    engine_->transport().transport().startAt(startPpq_, at, follower_.tempo(), pendingStart_ == Pending::Continue);
    followLeadOn_ = followLead_;
    nudgeOn_ = 0.0;
    earlyStart_ = true;
    pendingStart_ = Pending::None;
    resumePpq_ = -1.0;
}

void MidiStage::liftPluginPedal(int track, int channel, int port) noexcept
{
    auto& pedal = sustainPort_[static_cast<std::size_t>(track)];
    if (pedal < 0 || (port >= 0 && port != pedal))
        return;
    const int held = pedal;
    pedal = -1;
    if (! pushPedalLift(track, channel, held))
        liftOwed_[static_cast<std::size_t>(track)] = static_cast<std::int8_t>(channel); // a full block: next block
}

// A PLUGIN track's pedal lift, ALL NOTES OFF or ALL SOUND OFF that a full block refused, again in this block.
void MidiStage::retryOwed() noexcept
{
    static constexpr auto noLifts = [] {
        std::array<std::int8_t, base::kTracks> none {};
        none.fill(-1);
        return none;
    }();
    if (allOffOwed_ == 0 && chokeOwed_ == 0 && liftOwed_ == noLifts)
        return;
    auto& router = engine_->router();
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto bit = static_cast<std::uint16_t>(1u << t);
        if (auto& owed = liftOwed_[static_cast<std::size_t>(t)]; owed >= 0 && pushPedalLift(t, owed))
            owed = -1;
        for (auto* mask : {&allOffOwed_, &chokeOwed_})
        {
            if ((*mask & bit) == 0)
                continue;
            notes::NoteEvent end {};
            end.track = static_cast<std::uint8_t>(t);
            end.source = notes::NoteSource::Midi;
            end.kind = mask == &chokeOwed_ ? notes::NoteKind::Choke : notes::NoteKind::AllOff;
            if (! router.push(end))
                continue;
            router.forgetMidi(t);
            *mask = static_cast<std::uint16_t>(*mask & ~bit);
        }
    }
}

// CC64 = 0 to a PLUGIN track through the router. False: the block is full.
bool MidiStage::pushPedalLift(int track, int channel, int port) noexcept
{
    notes::NoteEvent up {};
    up.track = static_cast<std::uint8_t>(track);
    up.channel = static_cast<std::uint8_t>(channel);
    up.port = static_cast<std::uint8_t>(port);
    up.source = notes::NoteSource::Midi;
    up.kind = notes::NoteKind::Cc;
    up.key = 64;
    return engine_->router().push(up);
}

// The lane's instrument is about to be replaced by another (a scene switch: Engine::activateScene; the one left goes
// on living in its scene). A sustain pedal a keyboard holds down on it is lifted on it, straight to it, or it would
// still sustain when its scene comes back. The router's events of this block reach what comes next: a pedal lift
// still queued there has not reached this instrument (it is lifted too), and a press queued there is the next
// instrument's (the pedal stays noted as down). The pedal's own lift then reaches the new one.
void MidiStage::leaveInstrument(int track, sources::InstrumentSource& old) noexcept
{
    const int t = track & kTracksMask;
    auto& pedal = sustainPort_[static_cast<std::size_t>(t)];
    auto& owed = liftOwed_[static_cast<std::size_t>(t)];
    int queued = -1; // the pedal's last message queued this block: 0 a lift, 1 a press
    int channel = owed >= 0 ? owed : inChannel(t) - 1;
    if (engine_ != nullptr)
        for (const auto& e : engine_->router().pendingEvents())
            if (e.track == t && e.kind == notes::NoteKind::Cc && e.source == notes::NoteSource::Midi && e.key == 64)
            {
                queued = e.value >= 64.0f ? 1 : 0;
                channel = e.channel;
            }
    if ((pedal >= 0 || owed >= 0 || queued == 0) && channel >= 0)
    {
        notes::NoteEvent up {};
        up.track = static_cast<std::uint8_t>(t);
        up.channel = static_cast<std::uint8_t>(channel);
        up.source = notes::NoteSource::Midi;
        up.kind = notes::NoteKind::Cc;
        up.key = 64;
        old.push(up);
    }
    if (queued != 1)
        pedal = -1;
    owed = -1;
}

void MidiStage::releaseMidiInput(int track, int port) noexcept
{
    if (engine_ == nullptr)
        return;
    auto& router = engine_->router();
    if (router.settings(router.scene(), track).type == model::TrackType::Plugin)
        liftPluginPedal(track, inChannel(track) - 1, port);
    else
        sustainPort_[static_cast<std::size_t>(track)] = -1;
    router.releaseMidi(track, port);
}

bool MidiStage::pluginInput(const MidiInEvent& e, int frame) noexcept
{
    if (engine_ == nullptr)
        return false;
    auto& router = engine_->router();
    notes::NoteEvent msg {};
    msg.source = notes::NoteSource::Midi;
    msg.frame = static_cast<std::uint8_t>(frame);
    msg.port = e.port;
    msg.channel = static_cast<std::uint8_t>(channelOf(e.bytes[0]));
    msg.key = e.bytes[1] & 127;
    msg.velocity = e.bytes[2] & 127;
    using notes::NoteKind;
    switch (e.bytes[0] & 0xf0)
    {
        case 0x80: msg.kind = NoteKind::Off; break;
        case 0x90: msg.kind = msg.velocity == 0 ? NoteKind::Off : NoteKind::On; break;
        case 0xa0: msg.kind = NoteKind::PolyPressure; break;
        case 0xb0:
            msg.kind = msg.key == kCcAllNotesOff ? NoteKind::AllOff :
                       msg.key == kCcAllSoundOff ? NoteKind::Choke : NoteKind::Cc;
            msg.value = msg.velocity;
            break;
        case 0xc0: msg.kind = NoteKind::Program; break;
        case 0xd0: msg.kind = NoteKind::Pressure; msg.value = msg.key / 127.0f; break;
        case 0xe0:
            msg.kind = NoteKind::Bend;
            msg.value = static_cast<float>((msg.key | (msg.velocity << 7)) - 8192) / 4096.0f;
            break;
        default: return false;
    }
    // What only ends sound always goes. A continuous controller's later value in the block replaces its earlier one
    // there (NoteRouter::replaceMidi), so a bunched stream keeps its last value; the other messages keep their order,
    // and stay within the block's live share, like the notes (NoteRouter::kMaxLiveEvents), so they cannot crowd out
    // the sequencer's steps.
    const bool panic = msg.kind == NoteKind::AllOff || msg.kind == NoteKind::Choke;
    const bool pedal = msg.kind == NoteKind::Cc && msg.key == 64;
    const bool ends = panic || (pedal && msg.velocity < 64);
    const bool continuous = msg.kind == NoteKind::Bend || msg.kind == NoteKind::Pressure ||
                            msg.kind == NoteKind::PolyPressure || (msg.kind == NoteKind::Cc && continuousCc(msg.key));
    bool mapped = false;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (inChannel(t) != msg.channel + 1)
            continue;
        if (engine_->playback(router.scene(), t).printed)
        {
            // A frozen PLUGIN track: its channel stays the plug-in's keyboard (no pad triggers, no scene / pattern
            // select), and nothing on it reaches the plug-in until UNFREEZE. A panic still ends the notes UNFREEZE
            // would play on, as it ends a live track's.
            mapped = true;
            if (panic)
                engine_->sources().forgetHeld(t);
            continue;
        }
        if (router.settings(router.scene(), t).type != model::TrackType::Plugin)
            continue;
        mapped = true;
        msg.track = static_cast<std::uint8_t>(t);
        if (msg.kind == NoteKind::PolyPressure)
        {
            // The key sounds at the track's NOTE + its distance from 60 (pluginPlay): its pressure follows it there.
            const auto playing = static_cast<std::size_t>(router.scene() & (base::kScenes - 1));
            const int sounding = (e.bytes[1] & 127) + tracks_[playing][static_cast<std::size_t>(t)].notes[0] - 60;
            if (sounding < 0 || sounding > 127)
                continue;
            msg.key = static_cast<std::uint8_t>(sounding);
        }
        if (msg.kind == NoteKind::On)
        {
            if (router.pushMidi(t, frame, msg.key, msg.channel, msg.port, msg.velocity, msg.key - 60))
                ++notesIn_;
        }
        else if (msg.kind == NoteKind::Off)
            continue; // a key-up goes through midiOff
        else if ((continuous && router.replaceMidi(msg)) ||
                 ((ends || router.pending() < notes::NoteRouter::kMaxLiveEvents) && router.push(msg)))
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            if (panic)
            {
                router.forgetMidi(t);
                allOffOwed_ = static_cast<std::uint16_t>(allOffOwed_ & ~bit);
                chokeOwed_ = static_cast<std::uint16_t>(chokeOwed_ & ~bit);
            }
            if (pedal) // the sustain pedal: which port holds it down; a lift still owed is settled either way
            {
                sustainPort_[static_cast<std::size_t>(t)] =
                    msg.velocity >= 64 ? static_cast<std::int8_t>(msg.port) : -1;
                liftOwed_[static_cast<std::size_t>(t)] = -1;
            }
        }
        else if (pedal && msg.velocity < 64) // a full block refused the lift: it is sent in the next one
        {
            sustainPort_[static_cast<std::size_t>(t)] = -1;
            liftOwed_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(msg.channel);
        }
        else if (panic) // … and so is a refused ALL NOTES OFF / ALL SOUND OFF
        {
            auto& owed = msg.kind == NoteKind::Choke ? chokeOwed_ : allOffOwed_;
            owed = static_cast<std::uint16_t>(owed | 1u << t);
        }
    }
    return mapped;
}

void MidiStage::channelMessage(const MidiInEvent& e, int frame) noexcept
{
    if (! in_[static_cast<std::size_t>(Enable::NoteCc)]) // IN NOTE/CC (A.1)
        return;
    const int type = e.bytes[0] & 0xF0, ch = channelOf(e.bytes[0]);
    const int d1 = e.bytes[1] & 127, d2 = e.bytes[2] & 127;
    // The feedback guard: a CC the stage itself sent on this channel just before is a synth echoing its input (soft
    // THRU, merge); taking it would loop (a parameter that sends it again, a bank select read as scene select). ALL
    // NOTES / SOUND OFF only end sound: they always pass.
    if (type == 0xB0 && d1 != kCcAllNotesOff && d1 != kCcAllSoundOff &&
        echo_.echo(EchoGuard::Kind::Cc, ch, d1, d2, blockStart_ + frame))
    {
        ++echoes_;
        if (d1 == 64 && d2 < 64)
            pluginInput(e, frame); // a sustain pedal's lift only ends sound: a PLUGIN track still takes it
        return;
    }
    // A PLUGIN track's channel carries the full keyboard and its controllers, bank select included (pluginInput). The
    // channel's other tracks still get what is theirs below: a MIDI / AS-1 track its keys, a SAMPLE track layered on
    // the channel its pitched notes, CCs and bend. The low-key pad triggers and scene / pattern select stay off it.
    const bool instrument = pluginInput(e, frame);
    if (type == 0x80 || (type == 0x90 && d2 == 0))
    {
        // A key-up always passes (nothing hangs), with its release velocity (a Note On of velocity 0 has none).
        if (engine_ != nullptr)
        {
            echo_.release(ch, d1, blockStart_ + frame); // the key's next press is a real one (EchoGuard)
            engine_->router().midiOff(frame, static_cast<std::uint8_t>(d1), static_cast<std::uint8_t>(ch), e.port,
                                      static_cast<std::uint8_t>(type == 0x80 ? d2 : 0));
        }
        return;
    }
    if (instrument && type == 0xB0 && (d1 == kCcScene || d1 == kCcPattern))
    {
        ++ccsIn_; // the plug-in's bank select, not a scene / pattern select
        return;
    }
    if (remoteScene_ >= 0 &&
        blockStart_ + frame - remoteSceneAt_ > static_cast<std::int64_t>(kRemoteSelectWaitS * sampleRate_))
        remoteScene_ = -1; // the CC32 never came
    if (remoteScene_ >= 0)
    {
        // A p.88: other MIDI is ignored while a CC0 waits for its CC32, except what only ends sound (nothing hangs).
        const bool select = type == 0xB0 && (d1 == kCcScene || d1 == kCcPattern);
        const bool ends = type == 0xB0 && (d1 == kCcAllNotesOff || d1 == kCcAllSoundOff);
        if (! select && ! ends)
        {
            if (! instrument)
                ++ignored_;
            return;
        }
    }
    switch (type)
    {
        case 0x90: note(e, frame, instrument); return;
        case 0xA0: // poly pressure applies only to the held key
        case 0xD0: // channel pressure applies to every held key on the port and channel
            if (engine_ != nullptr)
                engine_->router().midiPressure(e.port, static_cast<std::uint8_t>(ch), type == 0xA0 ? d1 : -1,
                                               static_cast<std::uint8_t>(type == 0xA0 ? d2 : d1));
            return;
        case 0xB0:
            if (engine_ != nullptr && (d1 == kCcAllNotesOff || d1 == kCcAllSoundOff))
            {
                // The keys MIDI / AS-1 tracks hold from this port and channel end with an Off (their notes out end
                // with it); the channel's other held notes are forgotten (the AllOff below silences them).
                engine_->router().releaseMidiChannel(frame, e.port, static_cast<std::uint8_t>(ch));
                engine_->router().forgetMidiChannel(e.port, static_cast<std::uint8_t>(ch));
            }
            controlChange(ch, d1, d2, frame);
            return;
        case 0xE0: // pitch bend: the strip's PITCH mode, SAMPLE tracks of the channel (A.3)
        {
            if (engine_ == nullptr)
                return;
            const int v14 = d1 | (d2 << 7);
            for (int t = 0; t < base::kTracks; ++t)
                if (inChannel_[static_cast<std::size_t>(t)] == ch + 1 && trackIs(t, true))
                    engine_->ribbon().onPitchBend(t, v14);
            return;
        }
        default: // program change: a plug-in track's only
            if (! instrument)
                ++ignored_;
            return;
    }
}

// `instrument`: a PLUGIN track listens on the channel and has taken the key (pluginInput).
void MidiStage::note(const MidiInEvent& e, int frame, bool instrument) noexcept
{
    if (engine_ == nullptr)
        return;
    auto& router = engine_->router();
    const int ch = channelOf(e.bytes[0]), key = e.bytes[1] & 127, vel = e.bytes[2] & 127;
    const auto play = [&](int t, int semis) noexcept
    {
        if (router.pushMidi(t, frame, static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(ch), e.port,
                            static_cast<std::uint8_t>(vel), semis))
            ++notesIn_;
    };
    // MIDI IN TO MIDI TRACKS: a channel a MIDI / AS-1 track listens on is a keyboard's, and so is a PLUGIN track's;
    // notes 0–15 there do not also trigger tracks 1–16.
    const bool keyboard = keyboardNote(e, frame) || instrument;
    if (key < kTrackNotes && ! keyboard) // notes 0–15, any channel → track n + 1 (SAMPLE, and a DECK's play / pause)
    {
        if (trackIs(key, true) || router.settings(router.scene(), key).type == model::TrackType::Deck)
            play(key, 0);
        return;
    }
    if (key < kPitchedLow || key > kPitchedHigh)
    {
        if (! keyboard)
            ++ignored_;
        return;
    }
    const int scene = engine_->currentScene();
    for (int t = 0; t < base::kTracks; ++t) // mapped SAMPLE pitches and DECK hot cues
    {
        if (inChannel_[static_cast<std::size_t>(t)] != ch + 1)
            continue;
        if (model::isDeckCueKey(key) && router.settings(router.scene(), t).type == model::TrackType::Deck)
        {
            play(t, 0);
            continue;
        }
        if (! trackIs(t, true))
            continue;
        int semis = key - kPitchedRoot;
        if (model::usesMasterTempo(engine_->playback(scene, t).stretch))
            semis = clampi(semis, -kMasterTempoRange, kMasterTempoRange);
        play(t, semis);
    }
}

// MIDI IN TO MIDI TRACKS (the rule follows tristantinus's SP-16 APP, its own design): a Note On on the IN channel of a
// MIDI / AS-1 track of the current scene plays through that track, every key 0–127, at the router's MIDI convention
// (note 60 = no transpose: the track sends its NOTE + key − 60) and the key's velocity; the router pairs its Off by
// (port, channel, key), so the Off reaches the same track whatever changes meanwhile. A key that repeats a Note On the
// stage sent on this channel just before is an echo (EchoGuard): playing it would send it again, a loop. Once the key
// was let go, its next press is not (EchoGuard::release).
bool MidiStage::keyboardNote(const MidiInEvent& e, int frame) noexcept
{
    if (! inToNoteTracks_ || engine_ == nullptr)
        return false;
    auto& router = engine_->router();
    const int scene = router.scene();
    const int ch = channelOf(e.bytes[0]), key = e.bytes[1] & 127, vel = e.bytes[2] & 127;
    bool mapped = false, echo = false;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto type = router.settings(scene, t).type;
        if (inChannel_[static_cast<std::size_t>(t)] != ch + 1 ||
            (type != model::TrackType::Midi && type != model::TrackType::As1))
            continue;
        if (! mapped)
            echo = echo_.echo(EchoGuard::Kind::NoteOn, ch, key, vel, blockStart_ + frame);
        mapped = true;
        if (echo)
            continue;
        if (router.pushMidi(t, frame, static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(ch), e.port,
                            static_cast<std::uint8_t>(vel), key - kKeyboardRoot))
            ++notesIn_;
    }
    if (echo)
        ++echoes_;
    return mapped;
}

void MidiStage::select(int scene, int pattern) noexcept
{
    if (engine_ == nullptr || engine_->sampling().screenOpen() || ! engine_->switcher().switchable())
        return; // disabled while SAMPLING / EDIT is open
    const auto& st = engine_->switcher().state();
    engine_->switcher().request(scene < 0 ? st.scene : scene, pattern < 0 ? st.pattern : pattern);
}

void MidiStage::controlChange(int ch, int cc, int value, int frame) noexcept
{
    ++ccsIn_;
    if (engine_ == nullptr)
        return;
    if (cc == kCcScene || cc == kCcPattern)
    {
        // A p.88: the switch is fixed by the CC32 (PATTERN QUANTIZE applies from there); CC0 only holds the scene.
        // Any channel (v2); 1–16 select, ≥ 16 → 16, 0 is ignored.
        if (value == 0 || engine_->sampling().screenOpen())
            return;
        const int sel = (value > base::kScenes ? base::kScenes : value) - 1;
        if (cc == kCcScene)
        {
            remoteScene_ = sel;
            remoteSceneAt_ = blockStart_ + frame;
            return;
        }
        const int scene = remoteScene_;
        remoteScene_ = -1;
        select(scene, sel);
        return;
    }
    const int scene = engine_->currentScene();
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (inChannel_[static_cast<std::size_t>(t)] != ch + 1 || ! trackIs(t, false))
            continue; // SAMPLE, THRU and DECK tracks of the channel (A.3)
        if (cc == kCcAllNotesOff || cc == kCcAllSoundOff)
        {
            notes::NoteEvent off {};
            off.track = static_cast<std::uint8_t>(t);
            off.kind = notes::NoteKind::AllOff;
            off.source = notes::NoteSource::Midi;
            off.frame = static_cast<std::uint8_t>(frame);
            engine_->router().push(off);
            continue;
        }
        applyCc(scene, t, cc, value);
    }
}

void MidiStage::applyCc(int scene, int t, int cc, int value) noexcept
{
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {t});
    for (int unit = 0; unit < base::kLegacyInsertsPerTrack; ++unit)
    {
        const int k = cc - kFxCcFirst[unit];
        if (k < 0 || k >= base::kKnobs)
            continue;
        const int slot = fxbank::insertSlot(t, unit);
        const int type = engine_->fxScene(scene).slot[static_cast<std::size_t>(slot)].type;
        if (type < 0)
            return;
        const float v01 = static_cast<float>(value) / 127.0f;
        engine_->setFxKnob(scene, slot, type, k, v01);
        const auto id = static_cast<int>(params::fxParamId(unit, k));
        event(static_cast<int>(EngineEvent::Kind::MidiParam), t, scene, id, v01);
        return;
    }
    const params::ParamSpec* spec = params::forMidiCc(cc);
    if (spec == nullptr || spec->scope != params::ParamScope::Track)
    {
        ++ignored_;
        return;
    }
    double v = spec->fromMidi(value);
    if (spec->type == params::ParamType::Frames)
    {
        // START / LOOP START / LENGTH (CC 21–23): over the track's sample, not the parameter's 0…2^31 frames.
        const auto* buffer = engine_->sample(scene, t);
        if (buffer == nullptr || buffer->frames <= 0)
            return;
        v = std::round(static_cast<double>(buffer->frames) * value / 127.0);
    }
    if (bridge::applyParam(*engine_, spec->id, scope, static_cast<float>(v)))
        event(static_cast<int>(EngineEvent::Kind::MidiParam), t, scene, static_cast<int>(spec->id), static_cast<float>(v));
}
} // namespace engine::midi_rt
