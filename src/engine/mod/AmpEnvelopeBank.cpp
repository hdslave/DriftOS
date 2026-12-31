#include "engine/mod/AmpEnvelopeBank.h"
#include "base/simd/F32x4.h"
#include "model/Mode2000.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::mod
{
namespace
{
using model::ampenv::EnvStage;
constexpr float kVelocityScale = 1.0f / (127.0f * 127.0f);
constexpr std::int32_t kAgeMax = 1 << 30; // ≈ 6.7 h at 44.1 kHz: past any finite HOLD

std::int16_t lockIndex(const notes::LockSet* locks, int slot, EnvStage stage) noexcept
{
    float v = 0.0f;
    if (locks == nullptr || locks->values == nullptr || ! locks->get(slot, v))
        return -1;
    return static_cast<std::int16_t>(model::ampenv::clampIndex(stage, v));
}

std::int16_t lockVelocity(const notes::LockSet* locks) noexcept
{
    float v = 0.0f;
    if (locks == nullptr || locks->values == nullptr || ! locks->get(kLockSlotVelocity, v))
        return -1;
    return static_cast<std::int16_t>(model::ampenv::clampIndex(EnvStage::Attack, v)); // 0–127
}

void scale(float* g, int n, float by) noexcept
{
    using base::simd::F32x4;
    if (by == 1.0f)
        return;
    const auto gain = F32x4::splat(by);
    int i = 0;
    for (; i + 4 <= n; i += 4)
        (F32x4::load(g + i) * gain).store(g + i);
    for (; i < n; ++i)
        g[i] *= by;
}

// From `from` into g over a fade with `left` frames to go: g += (from - g) · (left - 1 - i) · step, for n ≤ left frames.
void fadeFrom(float* g, int n, float from, int left, float step) noexcept
{
    using base::simd::F32x4;
    const auto start = F32x4::splat(from), by = F32x4::splat(step), four = F32x4::splat(4.0f);
    const auto last = static_cast<float>(left - 1);
    auto rest = F32x4::set(last, last - 1.0f, last - 2.0f, last - 3.0f); // whole numbers: exact
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const auto now = F32x4::load(g + i);
        (now + (start - now) * rest * by).store(g + i);
        rest = rest - four;
    }
    for (; i < n; ++i)
        g[i] += (from - g[i]) * static_cast<float>(left - 1 - i) * step;
}
} // namespace

template <int N> void AmpEnvelopeLanes<N>::prepare(double sampleRate) noexcept
{
    tables_.prepare(sampleRate);
    const double rate = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    decayFactors_[0] = 1.0f;
    for (int i = 1; i <= model::ampenv::kMaxFiniteIndex; ++i)
        decayFactors_[static_cast<std::size_t>(i)] = static_cast<float>(
            std::pow(0.001, 1.0 / (rate * model::ampenv::decaySeconds(i))));
    for (int i = 0; i < 128; ++i)
        peakGain_[static_cast<std::size_t>(i)] = model::ampenv::velocityGain(i);
    m2kShutdownFrames_ = Mode2000AmpEnvelope::shutdownCurve(rate, m2kShutdown_);
    for (int lane = 0; lane < N; ++lane)
    {
        lanes_[static_cast<std::size_t>(lane)].base = AmpEnvParams {};
        reset(lane);
    }
}

template <int N> void AmpEnvelopeLanes<N>::setTempo(double bpm) noexcept
{
    tables_.setTempo(bpm);
}

template <int N> void AmpEnvelopeLanes<N>::setParams(int lane, const AmpEnvParams& p, double bpm) noexcept
{
    auto& base = lanes_[static_cast<std::size_t>(lane)].base;
    const bool bypassFlip = base.bypass != p.bypass;
    const bool decayChanged = base.decay != p.decay || base.sustain != p.sustain;
    base = p;
    if (decayChanged)
        updateDecay(lane);
    if (p.sync)
        tables_.setTempo(bpm);
    if (bypassFlip)
        bypassChanged(lane);
}

template <int N> void AmpEnvelopeLanes<N>::setModulation(int lane, AmpEnvField field, const ModValue* v) noexcept
{
    const int f = static_cast<int>(field);
    if (lane < 0 || lane >= N || f < 0 || f > static_cast<int>(AmpEnvField::Sustain))
        return;
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto bit = static_cast<std::uint8_t>(1u << f);
    if (v == nullptr)
        l.modMask = static_cast<std::uint8_t>(l.modMask & ~bit);
    else
    {
        l.mod[static_cast<std::size_t>(f)] = *v;
        l.modMask = static_cast<std::uint8_t>(l.modMask | bit);
    }
    if (field == AmpEnvField::Decay || field == AmpEnvField::Sustain)
        updateDecay(lane);
}

template <int N> int AmpEnvelopeLanes<N>::modulated(int lane, AmpEnvField field, int index) const noexcept
{
    const int f = static_cast<int>(field);
    if (lane < 0 || lane >= N || f < 0 || f > static_cast<int>(AmpEnvField::Sustain))
        return index;
    const auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (((l.modMask >> f) & 1u) == 0)
        return index;
    // VELOCITY / ATTACK 0–127, HOLD / RELEASE 0–128 (128 = INFINITY): the ParamSpec ranges the matrix normalises to.
    const int range = field == AmpEnvField::Hold || field == AmpEnvField::Release ? 128 : 127;
    const float r = static_cast<float>(range);
    const float v = l.mod[static_cast<std::size_t>(f)].apply(static_cast<float>(index) / r) * r;
    const int n = static_cast<int>(v + 0.5f);
    return n < 0 ? 0 : (n > range ? range : n);
}

template <int N> void AmpEnvelopeLanes<N>::setThru(int lane, bool thru) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (thru == (l.stage == static_cast<std::uint8_t>(AmpEnvStage::Thru)))
        return;
    reset(lane);
    if (thru)
    {
        setConst(lane, AmpEnvStage::Thru, 1.0f, AmpEnvTables::kInfinite);
        l.level = 1.0f;
    }
}

template <int N> void AmpEnvelopeLanes<N>::useScalarKernels(bool scalar) noexcept
{
    k_ = scalar ? &envk::scalarKernels() : &envk::vectorKernels();
}

template <int N> void AmpEnvelopeLanes<N>::reset(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    l.events = 0;
    l.gated = false;
    l.lockedRelease = l.lockedDecay = l.lockedSustain = -1;
    l.gateNote = false;
    l.noteId = notes::kNoNote;
    l.age = kAgeMax;
    l.holdEnd = AmpEnvTables::kInfinite;
    l.peak = 0.0f;
    l.decayGain = l.decayFactor = 1.0f;
    l.sustainGain = 0.0f;
    l.holdAfter = AmpEnvTables::kInfinite;
    l.level = 0.0f;
    l.m2kNote = false;
    l.m2kFade = 0;
    setConst(lane, AmpEnvStage::Idle, 0.0f, AmpEnvTables::kInfinite);
}

template <int N> bool AmpEnvelopeLanes<N>::finished(int lane) const noexcept
{
    const auto& l = lanes_[static_cast<std::size_t>(lane)];
    return l.stage == static_cast<std::uint8_t>(AmpEnvStage::Idle) && l.events == 0;
}

// --- events ---------------------------------------------------------------------------------------------------------

template <int N> void AmpEnvelopeLanes<N>::enqueue(int lane, const Event& e) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (l.stage == static_cast<std::uint8_t>(AmpEnvStage::Thru))
        return;
    auto& q = l.queue;
    int n = l.events;
    if (n == kMaxEvents) // full: the newest event replaces the latest queued one
        --n;
    // Keep frame order (the router sends in order; a stable insertion makes out-of-order calls safe too).
    int at = n;
    while (at > 0 && q[static_cast<std::size_t>(at - 1)].frame > e.frame)
    {
        q[static_cast<std::size_t>(at)] = q[static_cast<std::size_t>(at - 1)];
        --at;
    }
    q[static_cast<std::size_t>(at)] = e;
    l.events = static_cast<std::uint8_t>(n + 1);
}

template <int N>
void AmpEnvelopeLanes<N>::trigger(const notes::NoteEvent& t, bool gate, const Mode2000Note* m2k, TriggerPitch pitch) noexcept
{
    const int lane = t.track;
    if (lane < 0 || lane >= N)
        return;
    Event e;
    e.frame = static_cast<std::uint8_t>(t.frame < kFrames ? t.frame : kFrames - 1);
    switch (t.kind)
    {
        case notes::NoteKind::Off:
            e.type = EvRelease;
            e.noteId = t.noteId;
            break;
        case notes::NoteKind::AllOff:
            e.type = EvRelease;
            break;
        case notes::NoteKind::Choke:
            e.type = EvKill;
            break;
        case notes::NoteKind::Bend:
        case notes::NoteKind::Pressure:
        case notes::NoteKind::Cc:
        case notes::NoteKind::Program:
        case notes::NoteKind::PolyPressure:
        case notes::NoteKind::Expr:
            return; // expression: the MIDI and plugin sinks' business
        case notes::NoteKind::On:
        case notes::NoteKind::Half:
        case notes::NoteKind::LockOnly:
            e.type = EvTrigger;
            e.noteId = t.noteId;
            e.kind = t.kind;
            e.source = t.source;
            e.gate = gate;
            e.velocity = static_cast<std::uint8_t>(t.velocity < 1 ? 1 : (t.velocity > 127 ? 127 : t.velocity));
            e.lockVelocity = lockVelocity(t.locks);
            e.lockAttack = lockIndex(t.locks, kLockSlotAttack, EnvStage::Attack);
            e.lockHold = lockIndex(t.locks, kLockSlotHold, EnvStage::Hold);
            e.lockRelease = lockIndex(t.locks, kLockSlotRelease, EnvStage::Release);
            e.lockDecay = lockIndex(t.locks, static_cast<int>(model::LockSlot::AmpDecay), EnvStage::Attack);
            e.lockSustain = lockIndex(t.locks, static_cast<int>(model::LockSlot::AmpSustain), EnvStage::Attack);
            if (m2k != nullptr)
            {
                e.m2k = true;
                e.note = *m2k;
                e.pitch = pitch;
            }
            e.fromLevel = t.loopRestart && t.kind == notes::NoteKind::On;
            break;
    }
    enqueue(lane, e);
}

template <int N> void AmpEnvelopeLanes<N>::release(int lane, int frame) noexcept
{
    if (lane < 0 || lane >= N)
        return;
    Event e;
    e.type = EvRelease;
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame < kFrames ? frame : kFrames - 1));
    enqueue(lane, e);
}

template <int N> void AmpEnvelopeLanes<N>::kill(int lane, int frame) noexcept
{
    if (lane < 0 || lane >= N)
        return;
    Event e;
    e.type = EvKill;
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame < kFrames ? frame : kFrames - 1));
    enqueue(lane, e);
}

template <int N> void AmpEnvelopeLanes<N>::dropHits(int lane, int frame) noexcept
{
    if (lane < 0 || lane >= N)
        return;
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    std::uint8_t kept = 0;
    for (std::size_t i = 0; i < l.events; ++i)
        if (const Event& e = l.queue[i];
            e.type != EvTrigger || e.kind != notes::NoteKind::On || e.m2k || static_cast<int>(e.frame) > frame)
        {
            if (kept != i)
                l.queue[kept] = e;
            ++kept;
        }
    l.events = kept;
}

template <int N> void AmpEnvelopeLanes<N>::applyEvent(int lane, const Event& e) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto st = static_cast<AmpEnvStage>(l.stage);
    const bool active = st != AmpEnvStage::Idle;
    switch (e.type)
    {
        case EvKill:
            if (active && currentGain(lane) > 0.0f)
            {
                const float from = currentGain(lane);
                l.decayGain = 1.0f;
                setLinear(lane, AmpEnvStage::Kill, from, 0.0f, AmpEnvTables::kKillFrames);
            }
            else if (active)
                reset(lane);
            return;
        case EvRelease: // GATE pad up (ENV-008); One Shot envelopes ignore it
            if (! l.gated || (e.noteId != notes::kNoNote && e.noteId != l.noteId))
                return;
            l.gated = false;
            if (l.shape == M2k) // 2000 MODE: a looping END note decays, any other shuts down
            {
                l.m2k.startRelease();
                syncMode2000(lane);
            }
            else if (st == AmpEnvStage::Attack || st == AmpEnvStage::Hold)
                startRelease(lane);
            else if (st == AmpEnvStage::BypassIn || st == AmpEnvStage::Bypass)
                setLinear(lane, AmpEnvStage::BypassOut, l.level, 0.0f, tables_.bypassRampFrames());
            return;
        default:
            break;
    }
    const auto& p = l.base;
    bool restarts = false;
    switch (e.kind)
    {
        case notes::NoteKind::On: // ENV-007: every FULL and each of its repeats; a 2000 repeat only with Retrigger
            restarts = ! (mode2000_ && e.m2k) || e.source != notes::NoteSource::Retrigger || p.retrigger || ! active;
            break;
        case notes::NoteKind::Half:
            restarts = active && p.retrigger;
            break; // idle track: nothing starts (SEQ-011)
        default:
            break;
    }
    if (! restarts && e.kind == notes::NoteKind::On)
    {
        // 2000 MODE, a ratchet's repeat with RETRIGGER off: the sample starts again, so the 2000 envelope starts over
        // from the level it has reached, without a new attack, and its END timers follow the repeat.
        Event repeat = e;
        repeat.fromLevel = true;
        restart(lane, repeat);
        settle(lane);
        return;
    }
    if (restarts)
    {
        restart(lane, e);
        settle(lane); // attack 0 / hold 0: reach the segment that plays at this frame (a same-frame release sees it)
    }
    else if (active && e.lockRelease >= 0) // LockOnly / non-restarting HALF: the release lock still applies
        l.lockedRelease = e.lockRelease;
}

template <int N> bool AmpEnvelopeLanes<N>::stockZeroLock(int lane) const noexcept
{
    const auto& p = params(lane);
    return stockTiming(lane) && ! p.bypass && modulated(lane, AmpEnvField::Velocity, 0) == 0;
}

template <int N> void AmpEnvelopeLanes<N>::restart(int lane, const Event& e) noexcept
{
    if (lane < 0 || lane >= N)
        return;
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto& p = l.base;
    l.gated = l.gateNote = e.gate;
    l.noteId = e.noteId;
    l.lockedRelease = e.lockRelease; // locks apply at this trigger and revert at the next (ENV-010)
    l.m2kNote = mode2000_ && e.m2k;
    l.m2kFade = 0;
    // A hit plays its own envelope from silence, as on stock: the old note fades out on the voice's tail. BYPASS stays
    // at full level. A live loop's pass is the same take going on, so it keeps its level (except in the SP16 profile).
    const bool fromSilence =
        e.kind == notes::NoteKind::On && ! l.m2kNote && ! p.bypass && (stockProfile() || ! e.fromLevel);
    l.level = fromSilence ? 0.0f : currentGain(lane);
    l.decayGain = 1.0f;
    l.lockedDecay = e.lockDecay;
    l.lockedSustain = e.lockSustain;
    l.age = -static_cast<std::int32_t>(e.frame); // the block's end adds kFrames
    // The stored or locked values, with the matrix's modulation on top (FX-084).
    const int velIndex = modulated(lane, AmpEnvField::Velocity, e.lockVelocity >= 0 ? e.lockVelocity : p.velocity);
    if (l.m2kNote)
    {
        if (p.bypass) // Keep time underneath so a live bypass off can resume the envelope.
        {
            l.peak = configureMode2000(lane, e, velIndex);
            setLinear(lane, AmpEnvStage::BypassIn, l.level, 1.0f, tables_.bypassRampFrames());
        }
        else
            startMode2000(lane, e, velIndex);
        return;
    }
    updateDecay(lane);
    float peak = peakGain_[static_cast<std::size_t>(velIndex > 127 ? 127 : velIndex)];
    if (p.velocitySensitive) // PLY-041 / ENV-005: the ceiling scaled by (vel/127)²
        peak *= static_cast<float>(e.velocity) * static_cast<float>(e.velocity) * kVelocityScale;
    const auto hold = tables_.hold(
        static_cast<std::uint8_t>(modulated(lane, AmpEnvField::Hold, e.lockHold >= 0 ? e.lockHold : p.hold)),
        p.sync, stockTiming(lane));
    auto attack = tables_.attack(
        static_cast<std::uint8_t>(modulated(lane, AmpEnvField::Attack, e.lockAttack >= 0 ? e.lockAttack : p.attack)),
        p.sync, stockTiming(lane));
    // HALF goes on with the sounding sample. As on stock, its ATTACK starts from silence, so the sample closes first;
    // without an ATTACK it goes straight to the new peak. Its repeats (stock has none) climb from the level they find.
    const bool closes = e.kind == notes::NoteKind::Half && e.source != notes::NoteSource::Retrigger && l.level > 0.0f &&
                        attack.frames > 0 && ! p.bypass;
    if (! closes && l.level > 0.0f && attack.frames < AmpEnvTables::kDeclickFrames) // from a level: never a step
        attack = tables_.declickAttack();
    // HOLD counts from the trigger and includes the attack, but never cuts it short (ENV-002, as stock 1.60 plays
    // it): the release starts at whichever ends later, so HOLD 0 releases from the peak once the attack is done.
    l.holdEnd = hold == AmpEnvTables::kInfinite ? AmpEnvTables::kInfinite : std::max(hold, attack.frames);
    if (p.bypass)
    {
        l.peak = peak;
        setLinear(lane, AmpEnvStage::BypassIn, l.level, 1.0f, tables_.bypassRampFrames());
        return;
    }
    if (closes)
    {
        const std::int32_t close = tables_.halfCloseFrames();
        if (l.holdEnd != AmpEnvTables::kInfinite)
            l.holdEnd += close; // ATTACK and HOLD count from the end of the close
        l.peak = peak;
        l.nextAttack = attack;
        setLinear(lane, AmpEnvStage::Attack, l.level, 0.0f, close);
        l.closing = true;
        return;
    }
    startAttack(lane, peak, attack, l.holdEnd);
}

template <int N> float AmpEnvelopeLanes<N>::configureMode2000(int lane, const Event& e, int velIndex) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto& p = l.base;
    const double rate = tables_.sampleRate() > 0.0 ? tables_.sampleRate() : base::kEngineRate;
    // The knobs are the 2000's own parameters (ATTACK and DECAY 0–100, HOLD its DECAY MODE), read at the trigger with
    // locks and modulation, in ms as the AMP ENVELOPE screen reads them (model/Mode2000Envelope.h stageMs).
    const auto ms = [&](EnvStage stage, AmpEnvField field, int lock, int value)
    {
        const auto index = static_cast<std::uint8_t>(modulated(lane, field, lock >= 0 ? lock : value));
        return model::ampenv2000::stageMs(stage, index);
    };
    const float knob = static_cast<float>(model::mode2000::value(velIndex)) / 100.0f;
    Mode2000AmpEnvelope::Parameters q;
    q.attackMs = ms(EnvStage::Attack, AmpEnvField::Attack, e.lockAttack, p.attack);
    q.decayMs = ms(EnvStage::Release, AmpEnvField::Release, e.lockRelease, p.release);
    q.holdMs = ms(EnvStage::Hold, AmpEnvField::Hold, e.lockHold, p.hold);
    q.velocity = e.velocity;
    q.velocityToAttack = p.velocitySensitive ? p.velocityToAttack : 0;
    q.velocityToLevel = p.velocitySensitive ? p.velocityToLevel : 0;
    q.note = e.note;
    // HALF restarts the envelope on the sounding sample from its level, as DriftOS's own envelope does; so do a
    // ratchet's repeat with RETRIGGER off and a live loop's pass (fromLevel).
    if ((e.kind == notes::NoteKind::Half || e.fromLevel) && knob > 0.0f)
        q.startEighths = static_cast<int>(l.level / knob * (Mode2000AmpEnvelope::kFullScaleTarget * 8.0f) + 0.5f);
    l.m2k.configure(q, rate);
    l.holdEnd = l.holdAfter = AmpEnvTables::kInfinite;
    return knob;
}

template <int N> void AmpEnvelopeLanes<N>::startMode2000(int lane, const Event& e, int velIndex) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const float from = l.level; // the gain the restart left (0 for a new note)
    l.peak = configureMode2000(lane, e, velIndex);
    // A restart never steps down (as DriftOS's declick attack): a FULL restart of a sounding note starts the 2000's
    // attack from 0, and a HALF restart (or a fromLevel one) at a lower level starts at its new target, each faded
    // over kDeclickFrames. A HALF restart below the new target continues from its level, as VMPC's.
    const bool stepsDown = from > static_cast<float>(l.m2k.level()) * l.peak + 1e-6f;
    enterMode2000(lane, from, stepsDown ? AmpEnvTables::kDeclickFrames : 0);
}

template <int N> void AmpEnvelopeLanes<N>::enterMode2000(int lane, float from, std::int32_t fadeFrames) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    l.level = fadeFrames > 0 ? from : static_cast<float>(l.m2k.level()) * l.peak;
    l.m2kFrom = from;
    l.m2kFade = l.m2kFadeLen = fadeFrames;
    l.stage = static_cast<std::uint8_t>(AmpEnvStage::Attack);
    l.shape = M2k;
    l.a = l.target = l.peak;
    l.d = 0.0f;
    l.snap = false;
    l.pos = 0;
    l.len = AmpEnvTables::kInfinite;
    syncMode2000(lane); // a silent note (no level, or nothing of the sample left to play) is Idle at once
}

template <int N> void AmpEnvelopeLanes<N>::syncMode2000(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    switch (l.m2k.stage())
    {
        case Mode2000AmpEnvelope::Stage::Attack:
            l.stage = static_cast<std::uint8_t>(l.m2k.atTarget() ? AmpEnvStage::Hold : AmpEnvStage::Attack);
            return;
        case Mode2000AmpEnvelope::Stage::Decay:
        case Mode2000AmpEnvelope::Stage::Shutdown:
            l.stage = static_cast<std::uint8_t>(AmpEnvStage::Release);
            return;
        case Mode2000AmpEnvelope::Stage::Complete:
            l.gated = false;
            l.level = 0.0f;
            setConst(lane, AmpEnvStage::Idle, 0.0f, AmpEnvTables::kInfinite);
            return;
    }
}

template <int N> void AmpEnvelopeLanes<N>::bypassChanged(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto st = static_cast<AmpEnvStage>(l.stage);
    const std::int32_t ramp = tables_.bypassRampFrames();
    if (l.base.bypass) // on: unity while the voice plays (a released GATE note keeps fading out)
    {
        if (st == AmpEnvStage::Attack || st == AmpEnvStage::Hold ||
            (st == AmpEnvStage::Release && (l.gated || ! l.gateNote)))
        {
            const float from = currentGain(lane);
            l.decayGain = 1.0f;
            setLinear(lane, AmpEnvStage::BypassIn, from, 1.0f, ramp);
        }
        return;
    }
    if (st != AmpEnvStage::BypassIn && st != AmpEnvStage::Bypass)
        return;
    if (l.m2kNote) // 2000 MODE: back into the note's envelope where it now is (it kept time), or out if it has ended
    {
        if (l.m2k.complete())
            setLinear(lane, AmpEnvStage::BypassOut, l.level, 0.0f, ramp);
        else
            enterMode2000(lane, l.level, ramp);
        return;
    }
    const std::int32_t hold = l.holdEnd, age = l.age;
    if (hold != AmpEnvTables::kInfinite && age >= hold) // past its HOLD: the release, from the current level
    {
        startRelease(lane);
        return;
    }
    // Within HOLD (the attack counts as HOLD, ENV-002): the 2 ms ramp to the peak, then the rest of the hold.
    l.holdAfter =
        hold == AmpEnvTables::kInfinite ? AmpEnvTables::kInfinite : (hold - age > ramp ? hold - age - ramp : 0);
    setLinear(lane, AmpEnvStage::Attack, l.level, l.peak, ramp);
}

// --- segments -------------------------------------------------------------------------------------------------------

template <int N> void AmpEnvelopeLanes<N>::setConst(int lane, AmpEnvStage st, float value, std::int32_t frames) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    l.stage = static_cast<std::uint8_t>(st);
    l.shape = Const;
    l.a = l.target = value;
    l.d = 0.0f;
    l.snap = true;
    l.closing = false;
    l.pos = 0;
    l.len = frames;
}

template <int N>
void AmpEnvelopeLanes<N>::setLinear(int lane, AmpEnvStage st, float from, float to, std::int32_t frames) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    l.stage = static_cast<std::uint8_t>(st);
    l.shape = Linear;
    l.a = from;
    l.target = to;
    l.d = frames > 0 ? (to - from) / static_cast<float>(frames) : 0.0f;
    l.snap = true;
    l.closing = false;
    l.pos = 0;
    l.len = frames;
}

template <int N>
void AmpEnvelopeLanes<N>::setGeo(int lane, AmpEnvStage st, float asymptote, double term, double rho, float target,
                                 std::int32_t frames, bool snap) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    l.stage = static_cast<std::uint8_t>(st);
    l.shape = Geo;
    l.a = asymptote;
    l.term = term;
    l.target = target;
    l.snap = snap;
    l.closing = false;
    l.pos = 0;
    l.len = frames;
    double r = rho; // ρ^(2^b) by squaring: per-run powers without libm
    for (double& p : l.rhoPow)
    {
        p = r;
        r *= r;
    }
}

template <int N>
void AmpEnvelopeLanes<N>::startAttack(int lane, float peak, AmpEnvTables::Segment attack, std::int32_t holdEnd) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const float from = l.level;
    l.peak = peak;
    // holdEnd ≥ the attack (restart()): the attack runs to the peak, the rest of HOLD follows it.
    l.holdAfter = holdEnd == AmpEnvTables::kInfinite ? AmpEnvTables::kInfinite : holdEnd - attack.frames;
    if (l.base.attackCurve == EnvCurve::Linear || attack.frames == 0)
        setLinear(lane, AmpEnvStage::Attack, from, peak, attack.frames);
    else if (stockProfile())
    {
        setLinear(lane, AmpEnvStage::Attack, from, peak, attack.frames);
        l.shape = Cubic;
    }
    else
        setGeo(lane, AmpEnvStage::Attack, peak, static_cast<double>(from) - static_cast<double>(peak), attack.rho, peak,
               attack.frames, true);
}

template <int N> void AmpEnvelopeLanes<N>::startRelease(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto& p = l.base;
    const float from = l.level;
    const auto idx = static_cast<std::uint8_t>(
        modulated(lane, AmpEnvField::Release, l.lockedRelease >= 0 ? l.lockedRelease : p.release));
    const auto seg = tables_.release(idx, p.sync, stockTiming(lane));
    if (seg.frames == AmpEnvTables::kInfinite) // RELEASE = INFINITY: never completes (the voice ends with the sample)
        setConst(lane, AmpEnvStage::Release, from, AmpEnvTables::kInfinite);
    else if (! (from > 0.0f))
        setConst(lane, AmpEnvStage::Idle, 0.0f, AmpEnvTables::kInfinite);
    else if (p.releaseCurve == EnvCurve::Linear)
    {
        setLinear(lane, AmpEnvStage::Release, from, 0.0f, seg.frames);
        if (stockTiming(lane))
            l.shape = LinearRelease;
    }
    else if (stockProfile())
    {
        setLinear(lane, AmpEnvStage::Release, from, 0.0f, seg.frames);
        l.shape = Cubic;
    }
    else
        setGeo(lane, AmpEnvStage::Release, 0.0f, static_cast<double>(from), seg.rho, 0.0f, seg.frames, true);
}

template <int N> void AmpEnvelopeLanes<N>::enterNext(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    switch (static_cast<AmpEnvStage>(l.stage))
    {
        case AmpEnvStage::Attack:
            if (l.closing) // a HALF restart's sample is silent now: its attack
            {
                l.decayGain = 1.0f;
                startAttack(lane, l.peak, l.nextAttack,
                            l.holdEnd == AmpEnvTables::kInfinite ? AmpEnvTables::kInfinite
                                                                 : l.holdEnd - tables_.halfCloseFrames());
            }
            else if (l.holdAfter == 0)
                startRelease(lane);
            else
                setConst(lane, AmpEnvStage::Hold, l.peak, l.holdAfter);
            return;
        case AmpEnvStage::Hold:
            startRelease(lane);
            return;
        case AmpEnvStage::BypassIn:
            setConst(lane, AmpEnvStage::Bypass, 1.0f, AmpEnvTables::kInfinite);
            return;
        case AmpEnvStage::Release:
        case AmpEnvStage::Kill:
        case AmpEnvStage::BypassOut:
            l.gated = false;
            setConst(lane, AmpEnvStage::Idle, 0.0f, AmpEnvTables::kInfinite);
            return;
        case AmpEnvStage::Idle:
        case AmpEnvStage::Bypass:
        case AmpEnvStage::Thru:
            return; // infinite segments
    }
}

// --- rendering ------------------------------------------------------------------------------------------------------

template <int N> void AmpEnvelopeLanes<N>::renderRun(int lane, float* g, int n) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    while (n > 0)
    {
        int m = n;
        bool ends = false;
        if (l.len >= 0)
        {
            const std::int32_t rem = l.len - l.pos;
            if (rem <= m)
            {
                m = rem;
                ends = true;
            }
        }
        if (m > 0)
        {
            switch (l.shape)
            {
                case Const:
                    k_->fillConstant(g, m, l.a);
                    break;
                case Linear:
                    k_->fillLinear(g, m, l.a, l.d, static_cast<float>(l.pos + 1));
                    break;
                case LinearRelease:
                    // Count down the remaining frames so the gain stays positive through frame N - 1.
                    k_->fillLinear(g, m, 0.0f, l.d, static_cast<float>(l.pos + 1 - l.len));
                    break;
                case Cubic:
                {
                    const double target = static_cast<double>(l.target);
                    const double span = static_cast<double>(l.a) - target;
                    const double step = 1.0 / static_cast<double>(l.len);
                    for (int i = 0; i < m; ++i)
                    {
                        const double rest = static_cast<double>(l.len - l.pos - i - 1) * step;
                        g[i] = static_cast<float>(target + span * rest * rest * rest);
                    }
                    break;
                }
                case M2k:
                {
                    l.m2k.render(g, m, m2kShutdown_.data(), m2kShutdownFrames_, l.a); // the velocity knob
                    if (l.m2kFade > 0) // from m2kFrom into the envelope, linearly over m2kFadeLen frames
                    {
                        const int f = std::min(m, static_cast<int>(l.m2kFade));
                        fadeFrom(g, f, l.m2kFrom, l.m2kFade, 1.0f / static_cast<float>(l.m2kFadeLen));
                        l.m2kFade -= f;
                    }
                    syncMode2000(lane); // complete: Idle, a constant 0 from the next run
                    break;
                }
                default:
                {
                    // Lanes t·ρ^1…4 from the double state; step ρ^4. Then advance the state by ρ^m (binary powering).
                    const double t = l.term, r1 = l.rhoPow[0], r2 = l.rhoPow[1], r4 = l.rhoPow[2];
                    const envk::GeoSeed seed {{static_cast<float>(t * r1), static_cast<float>(t * r2),
                                              static_cast<float>(t * r2 * r1), static_cast<float>(t * r4)},
                                             static_cast<float>(r4)};
                    k_->fillGeometric(g, m, l.a, seed);
                    double f = 1.0;
                    for (int b = 0, mm = m; mm != 0; ++b, mm >>= 1)
                        if (mm & 1)
                            f *= l.rhoPow[static_cast<std::size_t>(b)];
                    l.term = t * f;
                    break;
                }
            }
            keepMode2000Time(lane, m);
            if (l.shape != M2k) // a 2000 note has no length: pos would only count up
                l.pos += m;
            if (ends && l.snap)
                g[m - 1] = l.target; // land exactly on the target (0 is exact silence)
            l.level = g[m - 1];
            if (decayMoving(lane))
            {
                const float sustain = l.sustainGain, factor = l.decayFactor;
                float gain = l.decayGain;
                for (int frame = 0; frame < m; ++frame)
                {
                    gain = sustain + (gain - sustain) * factor;
                    g[frame] *= gain;
                }
                l.decayGain = gain;
            }
            else
                scale(g, m, l.decayGain);
            g += m;
            n -= m;
        }
        else if (ends && l.snap)
            l.level = l.target; // zero-length segment (attack 0): jump to its end value
        if (ends)
            enterNext(lane);
    }
}

template <int N> void AmpEnvelopeLanes<N>::settle(int lane) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    while (l.len >= 0 && l.pos >= l.len)
    {
        if (l.snap)
            l.level = l.target;
        enterNext(lane);
    }
}

template <int N> void AmpEnvelopeLanes<N>::updateDecay(int lane) noexcept
{
    if (lane < 0 || lane >= N)
        return;
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto& p = l.base;
    const int decay = modulated(lane, AmpEnvField::Decay, l.lockedDecay >= 0 ? l.lockedDecay : p.decay);
    const int sustain = modulated(lane, AmpEnvField::Sustain, l.lockedSustain >= 0 ? l.lockedSustain : p.sustain);
    const float sustain01 = static_cast<float>(std::min(sustain, 127)) / 127.0f;
    l.decayFactor = decayFactors_[static_cast<std::size_t>(std::min(decay, 127))];
    l.sustainGain = sustain01 * sustain01;
}

template <int N> bool AmpEnvelopeLanes<N>::decayMoving(int lane) const noexcept
{
    const auto& l = lanes_[static_cast<std::size_t>(lane)];
    const auto st = stage(lane);
    // Once the gain is within −100 dB of the target, the constant-block path can take over.
    return ! l.m2kNote && l.decayFactor < 1.0f && std::fabs(l.decayGain - l.sustainGain) > 0.00001f &&
           (st == AmpEnvStage::Hold || st == AmpEnvStage::Release);
}

template <int N> bool AmpEnvelopeLanes<N>::constantBlock(int lane, float& value) const noexcept
{
    const auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (l.events != 0 || decayMoving(lane))
        return false;
    if (l.shape == M2k) // 2000 MODE: a note held at its target (or its decay at 0) with no timer in this block
    {
        if (l.m2kFade > 0 || ! l.m2k.holdsFor(kFrames))
            return false;
        value = l.m2k.heldGain() * l.a * l.decayGain; // renderRun's product, in its order
        return true;
    }
    if (l.shape != Const || (l.len >= 0 && l.len - l.pos < kFrames))
        return false;
    value = l.a * l.decayGain;
    return true;
}

template <int N> void AmpEnvelopeLanes<N>::keepMode2000Time(int lane, int n) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (! l.m2kNote || (l.stage != static_cast<std::uint8_t>(AmpEnvStage::BypassIn) &&
                        l.stage != static_cast<std::uint8_t>(AmpEnvStage::Bypass)))
        return;
    l.m2k.skip(n, m2kShutdown_.data(), m2kShutdownFrames_);
}

template <int N> void AmpEnvelopeLanes<N>::advanceConstant(int lane, int n) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    if (l.shape == M2k) // constantBlock's held 2000 note: renderRun's level (before DECAY), its time moved on
    {
        l.level = l.m2k.heldGain() * l.a;
        l.m2k.holdFor(n);
    }
    else
    {
        keepMode2000Time(lane, n);
        l.level = l.a;
    }
    l.age = l.age < kAgeMax ? l.age + n : l.age;
    if (l.len < 0)
        return;
    l.pos += n;
    if (l.pos >= l.len)
        enterNext(lane);
}

template <int N> void AmpEnvelopeLanes<N>::renderGain(int lane, float* gain) noexcept
{
    auto& l = lanes_[static_cast<std::size_t>(lane)];
    float v = 0.0f;
    if (constantBlock(lane, v))
    {
        k_->fillConstant(gain, kFrames, v);
        advanceConstant(lane, kFrames);
        return;
    }
    int at = 0;
    const int n = l.events;
    l.events = 0; // events applied below; finished() stays false until then because stage changes first
    for (int e = 0; e < n; ++e)
    {
        const Event ev = l.queue[static_cast<std::size_t>(e)];
        renderRun(lane, gain + at, ev.frame - at);
        at = ev.frame;
        applyEvent(lane, ev);
    }
    renderRun(lane, gain + at, kFrames - at);
    l.age = l.age < kAgeMax ? l.age + kFrames : l.age;
}

template <int N> bool AmpEnvelopeLanes<N>::takeConstantGain(int lane, float& gain) noexcept
{
    if (! constantBlock(lane, gain))
        return false;
    if (stage(lane) == AmpEnvStage::Thru)
        gain = 1.0f;
    else
        advanceConstant(lane, kFrames);
    return true;
}

template <int N> void AmpEnvelopeLanes<N>::process(int lane, float* l, float* r) noexcept
{
    float v = 0.0f;
    if (takeConstantGain(lane, v))
    {
        if (v == 1.0f)
            return; // bypass / unity peak: bit-transparent (NFR-030)
        if (v == 0.0f)
        {
            std::memset(l, 0, sizeof(float) * kFrames);
            std::memset(r, 0, sizeof(float) * kFrames);
            return;
        }
        k_->applyConstant(l, r, v, kFrames);
        return;
    }
    alignas(16) float gain[kFrames];
    renderGain(lane, gain);
    k_->applyGain(l, r, gain, kFrames);
}

template class AmpEnvelopeLanes<1>;
template class AmpEnvelopeLanes<kTracks>;
} // namespace engine::mod
