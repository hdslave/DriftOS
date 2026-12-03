// MidiStage, step 3: the receive side (Appendix A.3; ported from v1 PR #13 engine/midi/MidiEngine::processIn).
#include "engine/Engine.h"
#include "engine/bridge/ParamApply.h"
#include "engine/midi_rt/MidiStage.h"

#include <cmath>

namespace engine::midi_rt
{
namespace
{
constexpr int kTrackNotes = base::kTracks; // notes 0–15 trigger tracks 1–16 (any channel)
constexpr int kPitchedLow = 24, kPitchedHigh = 72, kPitchedRoot = 48;
constexpr int kMasterTempoRange = 12;      // M.TMP clamps ±12
constexpr int kCcScene = 0, kCcPattern = 32, kCcAllNotesOff = 123, kCcAllSoundOff = 120;
constexpr int kCcFx1 = 46, kCcFx2 = 63;    // FX1 / FX2 knobs 1–6
inline int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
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
    const auto type = engine_->router().settings(engine_->router().scene(), track).type;
    return type == model::TrackType::Sample || (! sampleOnly && type == model::TrackType::Thru);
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
    for (int p = 0; p < kMaxPorts; ++p)
    {
        auto& seen = generation_[static_cast<std::size_t>(p)];
        const auto generation = hub_.generation(p);
        if (seen != generation)
        {
            seen = generation;
            changedPorts_ |= 1u << p;
            queue_.discardPort(p);
            for (int t = 0; t < base::kTracks; ++t)
                releasePluginInput(t, p);
        }
    }
    queue_.collect(hub_, clock_, blockStart_, inputLatency());
    for (const DueEvent* d = queue_.begin(); d != queue_.end(); ++d)
        handle(*d);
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
            follower_.onTick(d.exactFrame);
            ++ticksIn_;
            lostHandled_ = false;
            if (pendingStart_ != Pending::None)
            {
                // Start / Continue: the transport is at the start position on this tick — on the fitted line's time of
                // it once locked (where correct() measures the phase from: no steering transient), else its own frame.
                double at = d.exactFrame - static_cast<double>(blockStart_), q = startPpq_;
                if (follower_.locked())
                {
                    at = follower_.lastTickTime() - static_cast<double>(blockStart_);
                    if (at < 0.0) // the line puts it in the previous block: where the clock is at this block's start
                    {
                        q = follower_.ppqAt(static_cast<double>(blockStart_));
                        at = 0.0;
                    }
                }
                tr.transport().startAt(q + nudgeOffset_, at, follower_.tempo());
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
            pendingStart_ = Pending::None;
            follower_.clearPosition();
            tr.command(TransportCmd {TransportCmd::Stop, 0.0});
            return;
        case 0xF2: // Song Position Pointer (sixteenths)
        {
            if (! in_[static_cast<std::size_t>(Enable::SongPosition)] || ! fromSync)
                return;
            const int pos16 = (e.bytes[1] & 127) | ((e.bytes[2] & 127) << 7);
            const double q = pos16 / 4.0;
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

void MidiStage::liftPluginPedal(int track, int channel, int port) noexcept
{
    auto& pedal = sustainPort_[static_cast<std::size_t>(track)];
    if (pedal < 0 || (port >= 0 && port != pedal))
        return;
    notes::NoteEvent up {};
    up.track = static_cast<std::uint8_t>(track);
    up.channel = static_cast<std::uint8_t>(channel);
    up.port = static_cast<std::uint8_t>(pedal);
    up.source = notes::NoteSource::Midi;
    up.kind = notes::NoteKind::Cc;
    up.key = 64;
    engine_->router().push(up);
    pedal = -1;
}

void MidiStage::releasePluginInput(int track, int port) noexcept
{
    if (engine_ == nullptr)
        return;
    auto& router = engine_->router();
    if (router.settings(router.scene(), track).type == model::TrackType::Plugin)
    {
        liftPluginPedal(track, inChannel(track) - 1, port);
        router.releaseMidi(track, port);
    }
    else
        sustainPort_[static_cast<std::size_t>(track)] = -1;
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
    bool mapped = false;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (inChannel(t) != msg.channel + 1 || router.settings(router.scene(), t).type != model::TrackType::Plugin)
            continue;
        mapped = true;
        msg.track = static_cast<std::uint8_t>(t);
        if (msg.kind == NoteKind::On)
        {
            if (router.pushMidi(t, frame, msg.key, msg.channel, msg.port, msg.velocity, msg.key - 60))
                ++notesIn_;
        }
        else if (msg.kind != NoteKind::Off && router.push(msg))
        {
            if (msg.kind == NoteKind::Choke || msg.kind == NoteKind::AllOff)
                router.forgetMidi(t);
            if (msg.kind == NoteKind::Cc && msg.key == 64)
                sustainPort_[static_cast<std::size_t>(t)] = msg.velocity >= 64 ? static_cast<std::int8_t>(msg.port) : -1;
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
    // Plug-in channels carry the full keyboard and its controllers, including bank select. A sample explicitly
    // layered on the same channel can still receive its pitched notes, CCs and bend below.
    const bool instrument = pluginInput(e, frame);
    if (type == 0x80 || (type == 0x90 && d2 == 0))
    {
        if (engine_ != nullptr)
            engine_->router().midiOff(frame, e.bytes[1] & 127, static_cast<std::uint8_t>(ch), e.port, e.bytes[2] & 127);
        return;
    }
    if (instrument)
    {
        if (type == 0xb0 && (d1 == kCcScene || d1 == kCcPattern))
        {
            ++ccsIn_;
            return;
        }
        if ((type == 0x90 && (d1 < kPitchedLow || d1 > kPitchedHigh)) ||
            type == 0xa0 || type == 0xc0 || type == 0xd0)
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
            ++ignored_;
            return;
        }
    }
    switch (type)
    {
        case 0x90: note(e, frame); return;
        case 0xB0: controlChange(ch, d1, d2, frame); return;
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
        default: ++ignored_; return; // program change, aftertouch: not received
    }
}

void MidiStage::note(const MidiInEvent& e, int frame) noexcept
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
    if (key < kTrackNotes) // notes 0–15, any channel → track n + 1 (SAMPLE only)
    {
        if (trackIs(key, true))
            play(key, 0);
        return;
    }
    if (key < kPitchedLow || key > kPitchedHigh)
    {
        ++ignored_;
        return;
    }
    const int scene = engine_->currentScene();
    for (int t = 0; t < base::kTracks; ++t) // notes 24–72 on the channel → each SAMPLE track of it, note − 48
    {
        if (inChannel_[static_cast<std::size_t>(t)] != ch + 1 || ! trackIs(t, true))
            continue;
        int semis = key - kPitchedRoot;
        if (engine_->playback(scene, t).stretch == model::StretchMode::MasterTempo)
            semis = clampi(semis, -kMasterTempoRange, kMasterTempoRange);
        play(t, semis);
    }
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
            continue; // SAMPLE and THRU tracks of the channel (A.3)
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
    if ((cc >= kCcFx1 && cc < kCcFx1 + base::kKnobs) || (cc >= kCcFx2 && cc < kCcFx2 + base::kKnobs))
    {
        // FX1 / FX2 knob k of the track's current effect (an Off slot ignores it).
        const int unit = cc >= kCcFx2 ? 1 : 0, k = cc - (unit == 0 ? kCcFx1 : kCcFx2);
        const int slot = fxbank::insertSlot(t, unit);
        const int type = engine_->fxScene(scene).slot[static_cast<std::size_t>(slot)].type;
        if (type < 0)
            return;
        const float v01 = static_cast<float>(value) / 127.0f;
        engine_->setFxKnob(scene, slot, type, k, v01);
        const auto id = static_cast<int>(params::ParamId::Fx1P1) + unit * base::kKnobs + k;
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
