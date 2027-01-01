#include "engine/midi_rt/MidiStage.h"

#include "engine/Engine.h"
#include "engine/ExchangeBits.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::midi_rt
{
namespace
{
constexpr int kSteerFrames = 2048; // the phase error is steered out over ~46 ms of the clock's tempo
constexpr double kMaxSteer = 0.05; // ±5 % rate while steering (plan §9.3)
constexpr int kAudioSteerFrames = 16384; // the audio input's grid: over ~370 ms (its beats jitter by a few ms)
constexpr double kAudioMaxSteer = 0.02;
} // namespace

MidiStage::MidiStage() noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
        inChannel_[static_cast<std::size_t>(t)] = outChannel_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(t + 1);
    outSched_.attach(&hub_);
    sustainPort_.fill(-1);
    liftOwed_.fill(-1);
    for (auto& port : ccCache_)
        for (auto& ch : port)
            ch.fill(-1);
}

void MidiStage::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    clock_.prepare(sampleRate_);
    queue_.prepare();
    follower_.prepare(sampleRate_);
    outSched_.reset();
    partNotes_.count = 0;
    partNotes_.previews = {};
    pluginRoutes_.windows = {};
    activeAudition_ = 0;
    auditionTrack_ = -1;
    clockOut_.prepare(sampleRate_);
    pendingStart_ = Pending::None;
    resumePpq_ = -1.0;
    master_ = Master::Unknown;
    followLead_ = followLeadOn_ = 0.0;
    lostHandled_ = false;
    bankPending_ = true;
    programPorts_ = 0;
    loadingPrograms_ = false;
    startedOnce_ = false;
    blockStart_ = 0;
    scalePadHits_ = {};
    audibleNoteMask_ = 0;
    mixerSent_ = {};
    mixerActive_ = false;
    nextMixerFrame_ = 0;
    padOutput_ = {};
    padPressurePending_ = false;
    keyOutput_ = {};
    numKeyOutputs_ = 0;
    echo_.prepare(sampleRate_);
    padChannelPressure_ = {};
    sustainPort_.fill(-1);
    liftOwed_.fill(-1);
    allOffOwed_ = chokeOwed_ = 0;
    changedPorts_ = 0;
    remoteScene_ = -1;
    for (int p = 0; p < kMaxPorts; ++p)
        generation_[static_cast<std::size_t>(p)] = hub_.generation(p);
    setCcResend(ccResend_);
    if (correctionInstalled_ && engine_ != nullptr)
        engine_->transport().transport().setCorrection(nullptr, nullptr);
    correctionInstalled_ = following_ = false;
}

void MidiStage::setEnable(bool output, Enable which, bool on) noexcept
{
    auto& enables = output ? out_ : in_;
    if (! output && which == Enable::StartStop && enables[static_cast<std::size_t>(which)] != on)
    {
        resumePpq_ = -1.0; // IN START/STOP/CONTINUE switched: nothing received before it is resumed from
        master_ = Master::Unknown;
        if (pendingStart_ != Pending::None)
        {
            pendingStart_ = Pending::None;
            follower_.clearPosition();
        }
    }
    if (output && which == Enable::NoteCc && ! on)
        mixerSent_ = {};
    if (! output && which == Enable::NoteCc && ! on && enables[static_cast<std::size_t>(which)])
        for (int t = 0; t < base::kTracks; ++t)
            releaseMidiInput(t); // IN NOTE/CC off: the key-ups will not arrive
    enables[static_cast<std::size_t>(which)] = on;
}

void MidiStage::setUnitOutPorts(std::uint32_t mask) noexcept
{
    if ((unitOut_ & ~mask) != 0)
        for (auto& track : mixerSent_)
            for (auto& control : track)
                control.ports &= mask;
    for (int p = 0; p < kMaxPorts; ++p)
        if (((unitOut_ ^ mask) & (1u << p)) != 0)
            outSched_.forgetPrograms(p);
    unitOut_ = mask;
}

void MidiStage::setProgramPerPattern(bool on) noexcept
{
    if (programPerPattern_ == on)
        return;
    programPerPattern_ = on;
    requestBankProgram();
}

void MidiStage::finishProjectPrograms(bool perPattern) noexcept
{
    programPerPattern_ = perPattern;
    loadingPrograms_ = false;
    startedOnce_ = false;
    requestBankProgram();
}

void MidiStage::setInChannel(int track, int channel) noexcept
{
    const int t = track & kTracksMask;
    auto& mapped = inChannel_[static_cast<std::size_t>(t)];
    const auto next = static_cast<std::int8_t>(std::clamp(channel, 0, kChannels));
    if (mapped != next && engine_ != nullptr &&
        engine_->router().settings(engine_->router().scene(), t).type == model::TrackType::Plugin)
        releaseMidiInput(t);
    mapped = next;
}

void MidiStage::setOutChannel(int track, int channel) noexcept
{
    // CH1–16, no OFF (A p.48).
    outChannel_[static_cast<std::size_t>(track & kTracksMask)] =
        static_cast<std::int8_t>(channel < 1 ? 1 : (channel > kChannels ? kChannels : channel));
}

void MidiStage::setSyncSource(SyncSource s) noexcept
{
    if (s != sync_)
        shownTempo_ = 0.0f; // the new source's tempo is shown once it has one
    sync_ = s;
}

void MidiStage::setSyncPorts(int dinPort, int usbPort) noexcept
{
    dinPort_ = dinPort & (kMaxPorts - 1);
    usbPort_ = usbPort & (kMaxPorts - 1);
}

void MidiStage::setCcResend(CcResend r) noexcept
{
    ccResend_ = r;
    for (auto& port : ccCache_)
        for (auto& ch : port)
            ch.fill(-1);
}

void MidiStage::setTrack(int scene, int track, const TxTrack& t) noexcept
{
    tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(track & kTracksMask)] = t;
}

bool MidiStage::setTrackParam(int scene, int track, params::ParamId id, float value) noexcept
{
    auto& tx = tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(track & kTracksMask)];
    if (id == params::ParamId::TrackType && value == static_cast<float>(model::TrackType::Midi))
        tx.as1Profile = false; // Generic MIDI, as its scene image has it: a preset picked later brings its own profile
    return applyTxParam(tx, id, value);
}

const TxTrack& MidiStage::track(int scene, int t) const noexcept
{
    return tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(t & kTracksMask)];
}

void MidiStage::beginPeriod(std::int64_t frame, std::int64_t timeNs, int frames, int leadFrames, double syncLeadFrames,
                            bool discontinuity) noexcept
{
    syncLead_ = syncLeadFrames > 0.0 ? syncLeadFrames : 0.0;
    clock_.period(frame, timeNs, frames, leadFrames, syncLead_, discontinuity);
    hub_.publishAnchor(clock_.anchor());
}

void MidiStage::updateFollowing() noexcept
{
    const bool midi = (sync_ == SyncSource::DinMidi || sync_ == SyncSource::UsbMidi) &&
                      in_[static_cast<std::size_t>(Enable::Clock)];
    const bool want = midi || followingGrid();
    if (midi != following_ || (midi && syncPort() != followPort_))
    {
        following_ = midi;
        followPort_ = syncPort(); // another master (DIN ↔ USB): its ticks start a fresh fit
        follower_.reset();
        pendingStart_ = Pending::None;
        resumePpq_ = -1.0;
        master_ = Master::Unknown;
        lostHandled_ = false;
    }
    if (want == correctionInstalled_ || engine_ == nullptr)
        return;
    engine_->transport().transport().setCorrection(want ? &MidiStage::correction : nullptr, want ? this : nullptr);
    correctionInstalled_ = want;
    if (! want)
    {
        shownTempo_ = 0.0f;
        event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, 0.0f);
    }
}

void MidiStage::correction(void* self, double ppq, double& bpm, double& phase, double& tempo) noexcept
{
    static_cast<MidiStage*>(self)->correct(ppq, bpm, phase, tempo);
}

void MidiStage::correct(double ppq, double& bpm, double& phase, double& followed) noexcept
{
    auto& tr = engine_->transport().transport();
    // NUDGE while following (FW setMidiNudgeOnUp/Down): a persistent offset of the phase, cleared by RESET. While held,
    // its rate goes straight to the transport (fed forward, whatever the amount: the steer only takes out the rest).
    const double feed = tr.nudge() != 0 ? tr.nudge() * static_cast<double>(tr.nudgeAmount()) : 0.0;
    // The master's rate: the transport's own already carries the NUDGE (an offset grown at that would gain feed² on
    // the transport, past the steer from about 22 %).
    const double qpfNow = bpm / (1.0 + feed) / (60.0 * sampleRate_);
    if (tr.nudge() != 0)
    {
        const double step = feed * qpfNow * kBlockFrames;
        nudgeOffset_ += step;
        nudgeOn_ += step;
    }

    double target = 0.0, tempo = 0.0;
    bool hasPhase = false;
    const bool audio = sync_ == SyncSource::AudioIn;
    if (followingGrid())
    {
        const BeatGrid& grid = activeGrid();
        if (! grid.valid || ! (grid.bpm > 0.0))
            return;
        tempo = grid.bpm;
        if (grid.mode != BeatGrid::Bpm)
        {
            // The master's beat in our quarters: beat phase from its time; BAR also places the beat in the bar.
            // The frame heard at beatNs is rendered `lead` earlier (the sync lead included); the audio input's grid
            // names that frame itself, without the sync lead (AudioBeatSync maps its input to the render).
            const double beatFrame = grid.beatFrame >= 0.0
                                         ? grid.beatFrame - syncLead_
                                         : clock_.frameOf(grid.beatNs) -
                                               static_cast<double>(clock_.anchor().leadNs) / clock_.anchor().nsPerFrame;
            const double qpf = tempo / (60.0 * sampleRate_);
            const double beatsSince = (static_cast<double>(blockStart_) - beatFrame) * qpf;
            const double period = grid.mode == BeatGrid::Bar ? 4.0 : 1.0;
            const double masterPhase = (grid.mode == BeatGrid::Bar ? (grid.beatInBar - 1) : 0) + beatsSince;
            const double ours = ppq - nudgeOffset_;
            double d = std::fmod(masterPhase - ours, period);
            d = d > period / 2 ? d - period : (d < -period / 2 ? d + period : d);
            target = ppq + d;
            hasPhase = true;
        }
    }
    else
    {
        if (! following_ || follower_.lost(blockStart_))
        {
            catchUp_ = false; // the clock that comes back is placed afresh (an adopted tick, or a new start)
            return;           // SYN-013: the last tempo is kept (the transport keeps its corrected rate)
        }
        // Before the lock (6 ticks): a run counted from a Start / Continue / SPP whose first ticks agree (a clean
        // clock that begins with the Start) is followed on them already, so a project tempo far from the master's
        // does not run ahead or behind until the lock. Ticks that disagree (a jittery clock) wait for the lock, on
        // the tempo those gave, unsteered (else the project tempo).
        const bool locked = follower_.locked();
        const double early = locked || ! follower_.positionKnown() ? 0.0 : follower_.earlyTempo();
        if (! locked && ! (early > 0.0))
        {
            if (earlyBpm_ > 0.0)
            {
                bpm = earlyBpm_ * (1.0 + feed);
                followed = earlyBpm_;
            }
            return;
        }
        tempo = locked ? follower_.tempo() : early;
        earlyBpm_ = locked ? 0.0 : early;
        if (! (tempo > 0.0))
            return;
        if (locked && ! follower_.hasPosition() && ! follower_.positionPending() && pendingStart_ == Pending::None)
        {
            // No Start / SPP placed the clock (sync switched on while playing, the clock back after a loss): the
            // transport keeps its bars and locks onto the nearest tick.
            // The tick is placed against what is heard: the render at the block start is heard the sync lead and the
            // device's lead later, so a unit already in time with the master stays where it is (no wobble, never a
            // tick off when the lead is over half a tick).
            const double ppf = tempo / (60.0 * sampleRate_);
            followLeadOn_ = followLead_;
            nudgeOn_ = nudgeOffset_;
            follower_.adoptPosition(
                ppq - nudgeOn_ +
                (follower_.lastTickTime() - static_cast<double>(blockStart_) - syncLead_ - followLeadOn_) * ppf);
        }
        // A Start / Continue that began ahead of its tick (startEarly) waits for it: the position is the tick's.
        if (! earlyStart_ && (locked ? follower_.hasPosition() : follower_.positionKnown()))
        {
            // The sync lead: the master leaves later than it is rendered (the analog filter loop on MASTER), so the
            // render runs that far ahead of the clock and is heard where it would be heard without the loop.
            // The device's lead too (followLead_): the ticks sit at arrival + input latency, the render is heard the
            // output lead later. Brought in gradually after a start (followLeadOn_), so it is steered, never jumped;
            // the NUDGE offset likewise (nudgeOn_; while the button is held it moves with it).
            const double slew = kFollowLeadSlew * kBlockFrames;
            followLeadOn_ += std::clamp(followLead_ - followLeadOn_, -slew, slew);
            if (tr.nudge() == 0)
            {
                const double qslew = slew * tempo / (60.0 * sampleRate_);
                nudgeOn_ += std::clamp(nudgeOffset_ - nudgeOn_, -qslew, qslew);
            }
            target = follower_.ppqAt(static_cast<double>(blockStart_) + syncLead_ + followLeadOn_) + nudgeOn_;
            hasPhase = true;
        }
    }
    double b = tempo * (1.0 + feed);
    if (hasPhase)
    {
        const double err = target - ppq; // quarters
        const double tick = 1.0 / base::kPpqn;
        const double qpf = tempo / (60.0 * sampleRate_);
        double maxSteer = audio ? kAudioMaxSteer : kMaxSteer;
        bool jump = false;
        if (audio)
            jump = std::fabs(err) > kAudioJump;
        else if (std::fabs(err) > 0.5 * tick)
        {
            // Far off: an SPP's new position, a lost tick or stretch of clock, is jumped onto. The few ticks a start
            // before the lock left are steered at up to kCatchUpSteer: no step skipped or played twice, no clock-out
            // tick doubled or dropped.
            jump = positionJump_ || ! catchUp_ || std::fabs(err) > kCatchUpTicks * tick;
            maxSteer = kCatchUpSteer;
        }
        else if (follower_.locked() && ! follower_.onPrior())
            catchUp_ = false; // on the locked clock (its own tempo, not the last run's): followed as it counts
        positionJump_ = false;
        if (jump)
            phase = err; // jump onto the clock
        else
        {
            double steer = err / (qpf * (audio ? kAudioSteerFrames : kSteerFrames));
            steer = steer > maxSteer ? maxSteer : (steer < -maxSteer ? -maxSteer : steer);
            b = tempo * (1.0 + feed + steer);
        }
    }
    bpm = b;
    followed = tempo; // the bars' tempo (Transport::barBpm): the steer and the NUDGE are left out
}

const BeatGrid& MidiStage::activeGrid() const noexcept
{
    if (sync_ == SyncSource::Link)
        return linkGrid_;
    return sync_ == SyncSource::AudioIn ? audioGrid_ : grid_;
}

bool MidiStage::syncLost() const noexcept
{
    switch (sync_)
    {
    case SyncSource::Internal: return false;
    case SyncSource::ProDjLink: return ! grid_.valid;
    case SyncSource::AudioIn: return ! audioGrid_.valid || audioGrid_.holding;
    case SyncSource::Link: return ! linkGrid_.valid;
    default: return following_ && (follower_.ticks() == 0 || follower_.lost(blockStart_));
    }
}

MidiStats MidiStage::stats() const noexcept
{
    MidiStats s;
    s.received = queue_.received();
    s.late = queue_.late();
    s.notesIn = notesIn_;
    s.ccsIn = ccsIn_;
    s.ticksIn = ticksIn_;
    s.sent = outSched_.sent();
    s.dropped = outSched_.dropped() + queue_.dropped() + hub_.inDropped() + hub_.outDropped();
    s.ignored = ignored_;
    s.echoes = echoes_;
    return s;
}
void MidiStage::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    a &= kTracksMask;
    b &= kTracksMask;
    if (a == b)
        return;
    auto& sc = tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))];
    std::swap(sc[static_cast<std::size_t>(a)], sc[static_cast<std::size_t>(b)]);
    if (! live)
        return;
    std::swap(sustainPort_[static_cast<std::size_t>(a)], sustainPort_[static_cast<std::size_t>(b)]);
    std::swap(liftOwed_[static_cast<std::size_t>(a)], liftOwed_[static_cast<std::size_t>(b)]);
    // The synths stay on the lanes' channels: after a step's own patch, each track makes sure of its patch on the new
    // one.
    auto &x = lockedPatch_[static_cast<std::size_t>(a)], &y = lockedPatch_[static_cast<std::size_t>(b)];
    std::swap(x, y);
    x.check = y.check = x.on || x.check || y.on || y.check;
    allOffOwed_ = exchangeBits(allOffOwed_, a, b);
    chokeOwed_ = exchangeBits(chokeOwed_, a, b);
    // Receive channels belong to the lanes. Lift a moved pedal if its original release can no longer reach it.
    if (inChannel(a) != inChannel(b))
    {
        liftPluginPedal(a, inChannel(b) - 1);
        liftPluginPedal(b, inChannel(a) - 1);
    }
    audibleNoteMask_ = exchangeBits(audibleNoteMask_, a, b);
    for (auto& pad : padOutput_)
        pad.track = exchangedTrack(pad.track, a, b);
    for (auto& key : keyOutput_)
        if (key.track >= 0)
            key.track = exchangedTrack(key.track, a, b);
    for (int i = 0; i < numHeldFx_; ++i) // a MIDI FX chain's held notes: their Offs still find them
    {
        auto& h = heldFx_[static_cast<std::size_t>(i)];
        h.track = static_cast<std::uint8_t>(exchangedTrack(h.track, a, b));
    }
    outSched_.exchangeOwners(a, b);
}

} // namespace engine::midi_rt
