// MidiStage, step 8: the transmit side (Appendix A.4; ported from v1 PR #13 engine/midi/MidiEngine::processOut).
#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::midi_rt
{
namespace
{
using model::LockSlot;
constexpr int kCcPb = 128, kCcAt = 129; // the ON CHANGE cache's slots of pitch bend and aftertouch
constexpr int kBendCentre = 8192;
constexpr std::int64_t kHeldFrames = std::int64_t {1} << 40; // a MIDI IN key's note: ended by its Off, not by time
constexpr std::uint8_t kChannelPressure = 1, kPolyPressure = 2;
constexpr std::array<LockSlot, kCcSlots> kCcLocks {LockSlot::Cc1P3, LockSlot::Cc1P4, LockSlot::Cc1P5, LockSlot::Cc1P6,
                                                   LockSlot::Cc2P1, LockSlot::Cc2P2, LockSlot::Cc2P3, LockSlot::Cc2P4,
                                                   LockSlot::Cc2P5, LockSlot::Cc2P6};
// The MOTION RECORD rows (engine::mod::midiMotionRow order): PITCH BEND, AFTER TOUCH, the CC slots, then CC3 / CC4.
constexpr int kRowPb = 0, kRowAt = 1, kRowCc = 2, kRowExtra = kRowCc + kCcSlots;
static_assert(kRowExtra + 2 * base::kKnobs == mod::kMidiMotionRows);
constexpr auto& kNoteLocks = model::kNoteSlots;

int lockOr(const notes::NoteEvent& e, LockSlot slot, int fallback) noexcept
{
    float v = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(static_cast<int>(slot), v))
        return static_cast<int>(std::lround(v));
    return fallback;
}
float lockOr(const notes::NoteEvent& e, LockSlot slot, float fallback) noexcept
{
    float v = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(static_cast<int>(slot), v))
        return v;
    return fallback;
}
// A sequencer step's own note: what can select a patch.
bool selectsPatch(const notes::NoteEvent& e) noexcept
{
    return e.source == notes::NoteSource::Sequencer && ! e.chordMember &&
           (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half);
}
bool hasPatchLock(const notes::NoteEvent& e) noexcept
{
    static constexpr auto kPatchLocks = [] { // in LockSet::maskHi
        std::uint64_t mask = 0;
        for (const auto slot : {LockSlot::MidiBankMsb, LockSlot::MidiBankLsb, LockSlot::MidiProgram})
            mask |= std::uint64_t {1} << (static_cast<int>(slot) - notes::LockSet::kWordSlots);
        return mask;
    }();
    return e.locks != nullptr && e.locks->values != nullptr && (e.locks->maskHi & kPatchLocks) != 0;
}
bool isNoteOut(model::TrackType t) noexcept { return t == model::TrackType::Midi || t == model::TrackType::As1; }

std::array<int, base::kMidiNotesPerStep> pitchesOf(const notes::NoteEvent& e, const TxTrack& track, bool mono) noexcept
{
    if (e.absoluteNote >= 0)
        return {e.absoluteNote, -1, -1, -1, -1, -1, -1, -1};
    if (e.notesLater)
        return {-1, -1, -1, -1, -1, -1, -1, -1};
    const int root = lockOr(e, LockSlot::MidiNote, static_cast<int>(track.notes[0])) + e.semitones;
    const int count = mono ? kAs1Tx.maxNotes : kGenericTx.maxNotes;
    std::array<int, base::kMidiNotesPerStep> pitches {-1, -1, -1, -1, -1, -1, -1, -1};
    for (int i = 0; i < count; ++i)
    {
        const auto index = static_cast<std::size_t>(i);
        const int offset = i == 0 ? 0 : lockOr(e, kNoteLocks[index], static_cast<int>(track.notes[index]));
        if ((i > 0 && offset == 0) || (e.restNotes >> i & 1) != 0)
            continue; // NOTE2–8 OFF, or a note that rests
        const int note = root + offset;
        // Only earlier chord members can already occupy this pitch.
        const auto end = pitches.begin() + i;
        if (note >= 0 && note <= 127 && std::find(pitches.begin(), end, note) == end)
            pitches[index] = note;
    }
    return pitches;
}
double stepFrames(double bpm, double sampleRate) noexcept
{
    return 0.25 * 60.0 / (bpm > 0.0 ? bpm : 120.0) * sampleRate;
}
// How late the note starts for its LENGTH, in steps (NoteEvent::swung).
double lateOf(const notes::NoteEvent& e) noexcept
{
    return e.swung == 0 ? 0.0 : e.swung / static_cast<double>(model::musictime::kSwingPerStep);
}
// The own velocities, lengths and starts of a step's chord notes, for a trigger at `velocity`: one test for a step
// without any.
// A strummed chord's event is one note of it and brings its own (NoteEvent::memberVelocity, memberLength).
notes::OwnNotes ownNotes(const notes::NoteEvent& e, int velocity, double bpm, double sampleRate) noexcept
{
    static constexpr auto kOwnLocks =
        notes::highBits(model::kNoteVelSlots) | notes::highBits(model::kNoteLenSlots) | notes::kDelayLocks;
    notes::OwnNotes own;
    if (e.locks == nullptr || (e.locks->maskHi & kOwnLocks) == 0 || e.locks->values == nullptr || e.absoluteNote >= 0)
        return own;
    own.any = true;
    const double framesPerStep = stepFrames(bpm, sampleRate), late = lateOf(e);
    for (std::size_t i = 0; i < own.lengths.size(); ++i)
    {
        float v = 0.0f;
        if (e.locks->get(static_cast<int>(model::kNoteVelSlots[i]), v))
            own.velocities[i] = static_cast<std::uint8_t>(model::ownVelocity(velocity, v));
        if (e.locks->get(static_cast<int>(model::kNoteLenSlots[i]), v))
            // Rounded down, as the step's own LENGTH is: it ends no later than a step that starts there.
            own.lengths[i] = std::max(1, static_cast<std::int32_t>(
                                             model::musictime::soundingLength(static_cast<double>(v), late) *
                                                 framesPerStep + 1e-6));
        if (e.locks->get(static_cast<int>(model::kNoteDelaySlots[i]), v))
            own.delays[i] = static_cast<std::int32_t>(static_cast<double>(v) * framesPerStep + 1e-6);
        own.delayed |= own.delays[i] > 0;
    }
    return own;
}
// Only the strip's current track(s) receive overrides. Project settings stay untouched.
struct StripOverrides
{
    std::uint32_t rows = 0;
    std::array<int, mod::kMidiMotionRows> values{};
    int velocity = -1;
    float length = -1;
};
StripOverrides overrides(Engine* engine, int track) noexcept
{
    StripOverrides out;
    if (! engine)
        return out;
    const auto& ribbon = engine->ribbon();
    const int bank = ribbon.userBank();
    if (bank < 0 || ! (ribbon.targetTracks() & (1u << track)))
        return out;
    for (int i = 0; i < model::kRibbonItems; ++i)
    {
        const auto id = ribbon.item(bank, i).target;
        if (id == mod::kNoDest)
            continue;
        const int r = mod::midiMotionRow(id);
        if (r < 0 && id != params::ParamId::MidiVelocity && id != params::ParamId::MidiLength)
            continue;
        const double value = params::spec(id).fromNormalised(static_cast<double>(ribbon.mapped(i)));
        if (r >= 0)
        {
            if (out.rows & (1u << r))
                continue;
            out.rows |= 1u << r;
            out.values[static_cast<std::size_t>(r)] = static_cast<int>(std::lround(value));
        }
        else if (id == params::ParamId::MidiVelocity)
            out.velocity = static_cast<int>(std::lround(value));
        else
            out.length = static_cast<float>(value);
    }
    return out;
}
int storedRow(const TxTrack& s, int row) noexcept
{
    if (row == kRowPb)
        return s.pitchBend;
    if (row == kRowAt)
        return s.aftertouch;
    if (row < kRowExtra)
        return s.ccValue[static_cast<std::size_t>(row - kRowCc)];
    return s
        .extraCc[static_cast<std::size_t>((row - kRowExtra) / base::kKnobs)]
                [static_cast<std::size_t>((row - kRowExtra) % base::kKnobs)]
        .value;
}
} // namespace

// One controller value (128 = pitch bend 14-bit, 129 = aftertouch) on every port; ON CHANGE skips a repeat.
void MidiStage::sendCc(std::uint32_t ports, int ch, int cc, int value, std::int64_t at) noexcept
{
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
    {
        if (! (m & 1u))
            continue;
        auto& cached = ccCache_[p][static_cast<std::size_t>(ch)][static_cast<std::size_t>(cc)];
        if (ccResend_ == CcResend::OnChange && cached == value)
            continue;
        cached = static_cast<std::int16_t>(value);
        const auto c = static_cast<std::uint8_t>(ch);
        if (cc == kCcPb)
            outSched_.message(static_cast<int>(p), static_cast<std::uint8_t>(0xE0 | c), static_cast<std::uint8_t>(value & 127),
                              static_cast<std::uint8_t>((value >> 7) & 127), 3, at);
        else if (cc == kCcAt)
            outSched_.message(static_cast<int>(p), static_cast<std::uint8_t>(0xD0 | c), static_cast<std::uint8_t>(value), 0,
                              2, at);
        else
            outSched_.cc(static_cast<int>(p), ch, cc, value, at);
    }
}

void MidiStage::sendControl(std::uint32_t ports, int ch, const TxControl& control, std::int64_t at) noexcept
{
    using Mode = model::MidiControlMode;
    constexpr int kDataMask = 127, kCcLsbOffset = 32, kNrpnMsb = 99, kNrpnLsb = 98, kEntryMsb = 6, kEntryLsb = 38;
    if (control.mode == Mode::Cc7)
    {
        sendCc(ports, ch, std::min<int>(control.number, kDataMask), std::min<int>(control.value, kDataMask), at);
        return;
    }

    using Cc = OutScheduler::Controller;
    const int hi = control.value >> 7;
    const int lo = control.value & kDataMask;
    const int msb = std::min<int>(control.number, kCcLsbOffset - 1);
    const int lsb = msb + kCcLsbOffset;
    const std::array<Cc, 2> pair {{Cc {msb, hi}, Cc {lsb, lo}}};
    const std::array<Cc, 4> nrpn {{Cc {kNrpnMsb, control.number >> 7}, Cc {kNrpnLsb, control.number & kDataMask},
                                   Cc {kEntryMsb, hi}, Cc {kEntryLsb, lo}}};
    const auto messages = control.mode == Mode::Cc14 ? std::span<const Cc>(pair) : std::span<const Cc>(nrpn);
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
    {
        if ((m & 1u) == 0)
            continue;
        auto& cache = ccCache_[p][static_cast<std::size_t>(ch)];
        const auto index = [](int n) { return static_cast<std::size_t>(n); };
        if (control.mode == Mode::Cc14 && ccResend_ == CcResend::OnChange && cache[index(msb)] == hi &&
            cache[index(lsb)] == lo)
            continue;
        // Each NRPN sets its address before data entry, even in ON CHANGE mode, because the select register is shared.
        if (outSched_.controllerGroup(static_cast<int>(p), ch, messages, at))
            for (const auto& message : messages)
                cache[index(message[0])] = static_cast<std::int16_t>(message[1]);
    }
}

MidiStage::Patch MidiStage::storedPatch(int scene, int pattern, int track) const noexcept
{
    using Program = model::PatternMidiProgram;
    const auto t = static_cast<std::size_t>(track & kTracksMask);
    const auto& tx = tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][t];
    const auto* pd = programPerPattern_ && pattern >= 0 ? engine_->sequencer().installed(scene, pattern) : nullptr;
    const auto selected = pd != nullptr ? pd->midiPrograms[t] : Program {};
    return {static_cast<std::uint8_t>(Program::resolve(selected.bankMsb, tx.bankMsb)),
            static_cast<std::uint8_t>(Program::resolve(selected.bankLsb, tx.bankLsb)),
            static_cast<std::uint8_t>(Program::resolve(selected.program, tx.program))};
}

bool MidiStage::playsAs1(int scene, int track) const noexcept
{
    return tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(track & kTracksMask)]
               .as1Profile &&
           engine_->router().settings(scene, track).type == model::TrackType::As1;
}

// BANK MSB / BANK LSB / PROG CHANGE step locks: the patch goes out just before the step's notes, the fields the step
// leaves free from the stored patch. The synth then keeps it: the steps after it send nothing until another one locks a
// patch, or a recall, PLAY or a pattern change ends it and the track's next step brings the stored patch back. A
// channel that has the patch already gets nothing, so a loop does not reload the synth.
bool MidiStage::lockPatch(const notes::NoteEvent& e, int scene, int pattern, std::uint32_t ports, std::int64_t at,
                          bool force) noexcept
{
    auto& held = lockedPatch_[static_cast<std::size_t>(e.track & kTracksMask)];
    const bool locks = hasPatchLock(e);
    if (! locks && ! held.check)
        return false;
    auto patch = held.patch;
    if (locks || ! held.on)
    {
        patch = storedPatch(scene, pattern, e.track);
        patch.msb = static_cast<std::uint8_t>(lockOr(e, LockSlot::MidiBankMsb, static_cast<int>(patch.msb)));
        patch.lsb = static_cast<std::uint8_t>(lockOr(e, LockSlot::MidiBankLsb, static_cast<int>(patch.lsb)));
        patch.program = static_cast<std::uint8_t>(lockOr(e, LockSlot::MidiProgram, static_cast<int>(patch.program)));
    }
    held = {patch, locks || held.on, ports == 0};
    const bool as1 = playsAs1(scene, e.track);
    const auto& profile = as1 ? kAs1Tx : kGenericTx;
    const int ch = (outChannel_[static_cast<std::size_t>(e.track & kTracksMask)] - 1) & (kChannels - 1);
    std::uint32_t sent = 0;
    for (auto left = ports; left != 0; left &= left - 1)
    {
        const int p = std::countr_zero(left);
        outSched_.forgetPrograms(p, hub_.takeUnknownPrograms(p));
        if (! force && outSched_.hasProgram(p, ch, as1, patch.msb, patch.lsb, patch.program))
            continue; // … unless another track on the channel, or a port plugged in since, changed it
        outSched_.bankProgram(p, ch, std::span(profile.preamble).first(static_cast<std::size_t>(profile.numPreamble)),
                              patch.msb, patch.lsb, patch.program, at, e.track);
        ccCache_[static_cast<std::size_t>(p)][static_cast<std::size_t>(ch)].fill(-1); // the new patch has its own
        sent |= 1u << p;
    }
    if (sent == 0)
        return false;
    // … and its own mix: the configured mixer controls go out again after it.
    for (std::size_t t = 0; t < mixerSent_.size(); ++t)
        if (((outChannel_[t] - 1) & (kChannels - 1)) == ch)
            for (auto& control : mixerSent_[t])
                control.ports &= ~sent;
    nextMixerFrame_ = blockStart_;
    return true;
}

void MidiStage::sendBankProgram(int scene, std::uint16_t mask, std::uint32_t ports, std::int64_t at,
                                std::uint32_t recallPorts, bool recall, bool force) noexcept
{
    const auto retry = outSched_.takeProgramRetries();
    ports &= hub_.outputMask();
    for (auto remaining = ports; remaining != 0; remaining &= remaining - 1)
    {
        const int p = std::countr_zero(remaining);
        outSched_.forgetPrograms(p, hub_.takeUnknownPrograms(p));
    }
    std::array<int, kChannels> lastTrack;
    lastTrack.fill(-1);
    for (int t = 0; t < base::kTracks; ++t)
        if ((mask >> t & 1u) != 0)
            lastTrack[static_cast<std::size_t>(outChannel_[static_cast<std::size_t>(t)] - 1)] = t;

    std::array<std::uint32_t, kChannels> recalledPorts {};
    std::uint16_t genericChannels = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if ((mask >> t & 1u) == 0)
            continue;
        const auto ti = static_cast<std::size_t>(t);
        const auto ch = static_cast<std::size_t>(outChannel_[ti] - 1);
        const auto bit = 1u << ch;
        const auto stored = storedPatch(scene, engine_->buffers().timing.pattern, t);
        // A retry of a full queue and a port plugged in get what the track plays: a step lock's patch while it holds.
        const auto [msb, lsb, program] = ! recall && lockedPatch_[ti].on ? lockedPatch_[ti].patch : stored;
        const bool as1 = playsAs1(scene, t);
        const auto& profile = as1 ? kAs1Tx : kGenericTx;
        // One synth channel can hold one program. Avoid intermediate AS-1 recalls on automatic changes.
        const bool automaticAs1 = as1 && !force;
        const bool changedOnly = automaticAs1 && as1SceneProgram_ == As1SceneProgram::Changed;
        const bool held = automaticAs1 && as1SceneProgram_ == As1SceneProgram::Hold;
        for (auto remaining = ports; remaining != 0; remaining &= remaining - 1)
        {
            const int p = std::countr_zero(remaining);
            if ((recallPorts & (1u << p)) != 0)
            {
                if (held || (changedOnly && (lastTrack[ch] != t ||
                    ((genericChannels & bit) == 0 &&
                     outSched_.hasProgram(p, static_cast<int>(ch), true, msb, lsb, program)))))
                    continue;
            }
            else if (retry[static_cast<std::size_t>(p)][ch] != t + 1)
                continue;
            outSched_.bankProgram(p, static_cast<int>(ch), std::span(profile.preamble).first(
                static_cast<std::size_t>(profile.numPreamble)), msb, lsb, program, at, t);
            recalledPorts[ch] |= 1u << p;
        }
        if (!as1)
            genericChannels |= static_cast<std::uint16_t>(bit);
    }
    // A patch can restore its own mix. Reapply configured mixer controls after its PC, including a retried one.
    for (std::size_t t = 0; t < mixerSent_.size(); ++t)
    {
        const auto recalled = recalledPorts[static_cast<std::size_t>(outChannel_[t] - 1)];
        if (recalled == 0)
            continue;
        nextMixerFrame_ = blockStart_;
        for (auto& control : mixerSent_[t])
            control.ports &= ~recalled;
    }
}

void MidiStage::sendMixer(int scene, std::uint16_t tracks, std::uint32_t ports, std::int64_t at) noexcept
{
    if (blockStart_ < nextMixerFrame_)
        return;
    nextMixerFrame_ = blockStart_ + static_cast<std::int64_t>(std::ceil(sampleRate_ * kLiveCcIntervalS));
    ports &= hub_.outputMask();
    for (std::size_t t = 0; t < mixerSent_.size(); ++t)
    {
        const auto& tx = tracks_[static_cast<std::size_t>(scene)][t];
        const int channel = outChannel_[t] - 1;
        for (std::size_t i = 0; i < tx.mixCc.size(); ++i)
        {
            auto& sent = mixerSent_[t][i];
            const int cc = tx.mixCc[i], value = tx.mixValue[i];
            if (!(tracks & (1u << t)) || cc < 0 || value < 0)
            {
                sent = {};
                continue;
            }
            if (cc != sent.number || value != sent.value || channel != sent.channel)
                sent = {cc, value, channel, 0};
            sent.ports &= ports;
            for (std::uint32_t todo = ports & ~sent.ports, p = 0; todo != 0; ++p, todo >>= 1)
            {
                if (!(todo & 1u))
                    continue;
                const OutScheduler::Controller message {cc, value};
                if (outSched_.controllerGroup(static_cast<int>(p), channel, {&message, 1}, at))
                {
                    sent.ports |= 1u << p;
                    ccCache_[p][static_cast<std::size_t>(channel)][static_cast<std::size_t>(cc)] =
                        static_cast<std::int16_t>(value);
                }
            }
        }
    }
}

void MidiStage::trackOut(const BlockContext& ctx, std::uint32_t ports) noexcept
{
    auto& router = engine_->router();
    const int scene = router.scene();
    const auto& fx = engine_->midiFx();
    std::uint16_t mask = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (isNoteOut(router.settings(scene, t).type))
            mask = static_cast<std::uint16_t>(mask | (1u << t));
    // STOP SOUND and solo exclusions gate external instruments just as they gate the audio strips.
    // STOP STEPS is handled by the note router and still allows live pads.
    const auto audible = static_cast<std::uint16_t>(mask & engine_->mixer().audibleMask());
    const auto ended = static_cast<std::uint16_t>(audibleNoteMask_ & ~audible);
    for (std::uint32_t left = ended, t = 0; left != 0; ++t, left >>= 1)
        if (left & 1u)
        {
            outSched_.trackNotesOff(static_cast<int>(t)); // its MIDI IN keys too (they are the track's notes)
            endKeyboardOut(static_cast<int>(t), false);
        }
    if (ended != 0) // their held MIDI FX notes ended with them
        for (int i = numHeldFx_ - 1; i >= 0; --i)
            if (((ended >> heldFx_[static_cast<std::size_t>(i)].track) & 1u) != 0)
                heldFx_[static_cast<std::size_t>(i)] = heldFx_[static_cast<std::size_t>(--numHeldFx_)];
    if (ended != 0)
        for (auto& pad : padOutput_)
            if (pad.track >= 0 && ((ended >> pad.track) & 1u) != 0)
                pad = {};
    if (auditionTrack_ >= 0 && ((audible >> auditionTrack_) & 1u) == 0)
    {
        activeAudition_ = 0;
        auditionTrack_ = -1;
    }
    audibleNoteMask_ = audible;
    const auto activePorts = ports & hub_.outputMask();
    const auto newProgramPorts = programPerPattern_ ? activePorts & ~programPorts_ : 0u;
    programPorts_ = activePorts;
    if (activePorts == 0 || mask == 0)
    {
        // No destination was recalled for this scene. Its first MIDI track still needs a program check.
        lastScene_ = -1;
        if (mixerActive_)
            mixerSent_ = {};
        mixerActive_ = false;
        if (outSched_.hasProgramRetries())
            outSched_.takeProgramRetries();
        endKeyboardOut(-1, true); // no output: a held key must not sound until its Off can no longer be sent
        endAllHeldFx();           // nor what a MIDI FX chain holds for it
        activeAudition_ = 0;
        auditionTrack_ = -1;
        return;
    }

    // BANK / PROGRAM: force initial and explicit recalls, apply the AS-1 policy to automatic switches.
    const bool sceneChanged = scene != lastScene_;
    lastScene_ = scene;
    const bool firstStart = ctx.startedThisBlock && ! startedOnce_;
    if (ctx.startedThisBlock)
        startedOnce_ = true;
    const auto& timing = engine_->buffers().timing;
    const int oldPattern = lastPattern_;
    const bool patternChanged = programPerPattern_ && timing.pattern != lastPattern_;
    lastPattern_ = timing.pattern;
    if ((sceneChanged || patternChanged || ctx.startedThisBlock) && ccResend_ == CcResend::OnChange)
        setCcResend(ccResend_); // the newly recalled patch can reset its controllers
    const bool splitRecall = timing.boundary.has && ((sceneChanged && timing.sceneChanged) || patternChanged);
    const auto recallFrame = blockStart_ + (splitRecall ? timing.boundary.frame : 0);
    const bool forceProgram = firstStart || bankPending_;
    const bool recall = sceneChanged || patternChanged || forceProgram || (programPerPattern_ && ctx.startedThisBlock);
    if (recall && ! loadingPrograms_)
    {
        if (bankPending_)
            mixerSent_ = {}; // a project load or explicit program recall restores its external mix
        nextMixerFrame_ = blockStart_;
        bankPending_ = false;
    }
    const auto recallPorts = recall ? activePorts : newProgramPorts;
    // A step that locks its patch on the frame of a recall sends the one patch: the synth loads no other before it.
    std::uint16_t lockedAtRecall = 0;
    if (recall && ! loadingPrograms_ && out_[static_cast<std::size_t>(Enable::NoteCc)])
        for (const auto& e : router.performanceEvents())
            if (selectsPatch(e) && hasPatchLock(e) && blockStart_ + e.frame == recallFrame &&
                ((audible >> e.track) & 1u) != 0)
                lockedAtRecall = static_cast<std::uint16_t>(lockedAtRecall | (1u << e.track));
    if (! loadingPrograms_ && (recall || recallPorts != 0 || outSched_.hasProgramRetries()))
        sendBankProgram(scene, static_cast<std::uint16_t>(mask & ~lockedAtRecall), activePorts, recallFrame,
                        recallPorts, recall, forceProgram);
    // Their steps' patches end there. Without a recall PLAY and a pattern change end them too, and the track's next
    // step brings its own back: a pattern sounds the same whatever played before it.
    const bool recalled = recall && ! loadingPrograms_, turned = ctx.startedThisBlock || timing.pattern != oldPattern;
    const auto lockEnd = recalled || ctx.startedThisBlock || ! timing.boundary.has ? recallFrame
                                                                                  : blockStart_ + timing.boundary.frame;
    auto ending = static_cast<std::uint16_t>(recalled ? mask : turned ? 0xFFFFu : 0u);
    if (as1SceneProgram_ == As1SceneProgram::Hold && ! forceProgram) // … but an AS-1 that takes no recall keeps its own
        for (int t = 0; t < base::kTracks; ++t)
            if (playsAs1(scene, t))
                ending = static_cast<std::uint16_t>(ending & ~(1u << t));
    const auto endLocks = [&](std::uint32_t tracks) noexcept {
        for (auto left = tracks & ending; left != 0; left &= left - 1)
        {
            auto& held = lockedPatch_[static_cast<std::size_t>(std::countr_zero(left))];
            held = {{}, false, ! recalled && (held.on || held.check)};
        }
        ending = static_cast<std::uint16_t>(ending & ~tracks);
    };
    if (! out_[static_cast<std::size_t>(Enable::NoteCc)]) // OUT NOTE/CC (A.1)
    {
        endKeyboardOut(-1, true);
        endAllHeldFx();
        if (activeAudition_)
            outSched_.endAudition(activeAudition_, blockStart_);
        activeAudition_ = 0;
        auditionTrack_ = -1;
        stripRows_ = {};
        endLocks(ending);
        return;
    }

    mixerActive_ = true;
    sendMixer(scene, static_cast<std::uint16_t>(mask & ~lockedAtRecall), ports, recallFrame);
    std::int64_t patchedAt = -1; // the last patch a step sent
    for (const auto& e : router.performanceEvents())
    {
        const int t = e.track;
        const std::int64_t at = blockStart_ + e.frame;
        const bool preview = e.source == notes::NoteSource::Preview;
        if (preview && e.kind == notes::NoteKind::Off)
        {
            outSched_.endAudition(e.noteId, at);
            if (e.noteId == activeAudition_)
            {
                activeAudition_ = 0;
                auditionTrack_ = -1;
            }
            continue;
        }
        // A step's patch first: also a muted track's, which then waits for its next step that sounds.
        if (! loadingPrograms_ && ((mask >> t) & 1u) != 0 && selectsPatch(e))
        {
            const bool after = at >= recallFrame;
            if (at >= lockEnd)
                endLocks(1u << t);
            const int from = engine_->midiSceneAt(e.frame),
                      pattern = after || oldPattern < 0 ? timing.pattern : oldPattern;
            // The recall left this one to the step. Like the recall, it reloads a patch an AS-1 has only when ALWAYS.
            const bool reloads = forceProgram || as1SceneProgram_ == As1SceneProgram::Always || ! playsAs1(from, t);
            const bool recalls = after && ((lockedAtRecall >> t) & 1u) != 0 && reloads;
            const auto heard = ((audible >> t) & 1u) != 0 ? activePorts : 0u;
            if ((from == scene || isNoteOut(router.settings(from, t).type)) &&
                lockPatch(e, from, pattern, heard, at, recalls))
                patchedAt = at;
        }
        if (e.stripKey || ! (audible >> t & 1u))
            continue;
        if (e.kind == notes::NoteKind::AllOff || e.kind == notes::NoteKind::Choke)
        {
            lockedRows_[static_cast<std::size_t>(t)] = 0;
            outSched_.trackNotesOff(t);
            if (auditionTrack_ == t)
            {
                activeAudition_ = 0;
                auditionTrack_ = -1;
            }
            endKeyboardOut(t, false);
            for (int i = numHeldFx_ - 1; i >= 0; --i)
                if (heldFx_[static_cast<std::size_t>(i)].track == t)
                    heldFx_[static_cast<std::size_t>(i)] = heldFx_[static_cast<std::size_t>(--numHeldFx_)];
            for (auto& pad : padOutput_)
                if (pad.track == t)
                    pad = {};
            continue;
        }
        auto* pad = e.source == notes::NoteSource::Pad && e.pad >= 0 && e.pad < base::kPads
                        ? &padOutput_[static_cast<std::size_t>(e.pad)] : nullptr;
        if (e.source == notes::NoteSource::Midi) // a MIDI IN key (MIDI IN TO MIDI TRACKS)
        {
            // A track with MIDI FX plays the key through its chain (Engine::stepMidiFx, held; midiFxOut). A key's Off
            // ends whatever was sent for it either way, so a chain added or removed while the key is down leaves no
            // note hanging.
            const bool off = e.kind == notes::NoteKind::Off;
            if (off || ! fx.routes(t))
                keyboardOut(e, engine_->midiSceneAt(e.frame), ports, at);
            if (off && ! fx.routes(t))
                endHeldFx(static_cast<std::uint32_t>(e.noteId), at);
            continue;
        }
        if (pad != nullptr && pad->noteId == e.noteId &&
            (e.kind == notes::NoteKind::Pressure || e.kind == notes::NoteKind::Off))
        {
            const auto pressure = e.kind == notes::NoteKind::Pressure ? e.velocity : std::uint8_t{0};
            if (engine_->pressureFollow().eases() || pad->lifted || pad->level != static_cast<float>(pad->target))
            {
                pad->target = pressure; // AT ATTACK / RELEASE: easePadPressure sends the eased value
                pad->lifted = pad->lifted || e.kind == notes::NoteKind::Off;
                continue;
            }
            if (pad->mode == kPolyPressure && pressure != pad->pressure)
                sendPolyPressure(*pad, ports, pressure, at);
            pad->pressure = pressure;
            pad->target = pressure; // AT ATTACK / RELEASE turned on mid-press eases on from the value sent, not from 0
            pad->level = static_cast<float>(pressure);
            if (e.kind == notes::NoteKind::Off)
                *pad = {};
            continue;
        }
        if (e.kind != notes::NoteKind::On && e.kind != notes::NoteKind::Half)
            continue; // Off: the LENGTH gate ends the note (the sequencer's gate has the same length)
        const int noteScene = engine_->midiSceneAt(e.frame);
        if (noteScene != scene && !isNoteOut(router.settings(noteScene, t).type))
            continue;
        const auto& s = tracks_[static_cast<std::size_t>(noteScene)][static_cast<std::size_t>(t)];
        const int ch = (outChannel_[static_cast<std::size_t>(t)] - 1) & (kChannels - 1);
        if (preview)
        {
            if (! e.chordMember)
            {
                activeAudition_ = e.noteId;
                auditionTrack_ = t;
            }
            if (e.noteId != activeAudition_)
                continue;
        }
        const std::int32_t audition = preview ? e.noteId : 0;
        if (e.chordMember)
        {
            if (! fx.routes(t) || e.dry)
                for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
                    if (m & 1u)
                        outSched_.note(static_cast<int>(p), ch, e.absoluteNote, e.velocity, at, e.memberLength, t, audition);
            continue; // the original hit already sent the CC rows
        }
        // CC1 / CC2 (A p.51: "sent when pressing pads of a MIDI track or triggered by a sequence"): the ACTIVE values,
        // unless bypassed, just before the trigger's notes. CC1 P1 / P2 are pitch bend and aftertouch.
        // A MOTION RECORD lane of the row (engine::mod::MotionPlayer) plays in the stored value's place; a step lock of
        // the row wins on its note (laneOut leaves the row alone until the track's next note).
        const auto ti = static_cast<std::size_t>(t);
        const auto& motion = engine_->motion();
        const std::uint32_t lanes = noteScene == scene ? motion.midiRows(t) : 0;
        std::uint32_t locked = 0;
        const auto strip = noteScene == scene ? overrides(engine_, t) : StripOverrides{};
        const auto laneOr = [&](int row, int stored) noexcept
        {
            if (strip.rows & (1u << row))
            {
                stripRows_[ti] |= 1u << row;
                return strip.values[static_cast<std::size_t>(row)];
            }
            if ((lanes >> row & 1u) == 0)
                return stored;
            const int lane = motion.midiRowValue(t, row);
            laneSent_[ti][static_cast<std::size_t>(row)] = {static_cast<std::int16_t>(lane), motion.slot()};
            laneValid_[ti] |= 1u << row;
            return lane;
        };
        const auto value = [&](int row, LockSlot lock, int stored) noexcept {
            float v = 0.0f;
            if (e.locks == nullptr || e.locks->values == nullptr || ! e.locks->get(static_cast<int>(lock), v))
                return laneOr(row, stored);
            locked |= 1u << row;
            return static_cast<int>(std::lround(v));
        };
        if (! s.cc1Bypass && s.pitchBendActive)
            sendCc(ports, ch, kCcPb, value(kRowPb, LockSlot::PitchBend, static_cast<int>(s.pitchBend)) + kBendCentre, at);
        if (! s.cc1Bypass && s.aftertouchActive && (pad == nullptr || s.padAftertouchMode != kChannelPressure))
            sendCc(ports, ch, kCcAt, value(kRowAt, LockSlot::Aftertouch, static_cast<int>(s.aftertouch)), at);
        for (int i = 0; i < kCcSlots; ++i)
        {
            const auto si = static_cast<std::size_t>(i);
            if (s.ccActive[si] && ! (i < 4 ? s.cc1Bypass : s.cc2Bypass))
                sendCc(ports, ch, s.ccNumber[si], value(kRowCc + i, kCcLocks[si], static_cast<int>(s.ccValue[si])), at);
        }
        for (std::size_t page = 0; page < s.extraCc.size(); ++page)
            if (! s.extraCcBypass[page])
                for (std::size_t k = 0; k < s.extraCc[page].size(); ++k)
                    if (auto control = s.extraCc[page][k]; control.active)
                    {
                        const int row = kRowExtra + static_cast<int>(page * s.extraCc[page].size() + k);
                        control.value = static_cast<std::uint16_t>(laneOr(row, control.value));
                        sendControl(ports, ch, control, at);
                    }
        if (noteScene == scene)
            lockedRows_[ti] = locked;
        const auto play = notePlay(e, noteScene, ctx.bpm);
        const auto& played = play.keys;
        if (! fx.routes(t) || e.dry) // a MIDI FX chain plays this track's notes (midiFxOut)
            for (std::size_t i = 0; i < played.size(); ++i)
                if (played[i] >= 0)
                    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
                        if (m & 1u)
                            outSched_.note(static_cast<int>(p), ch, played[i], play.own.velocity(i, play.velocity), at,
                                           play.own.length(i, play.length), t, audition);
        if (pad != nullptr)
        {
            if (pad->track >= 0 && pad->lifted && pad->pressure > 0 && pad->mode == kPolyPressure)
                sendPolyPressure(*pad, ports, 0, at); // a press during the last one's RELEASE: its keys let go
            *pad = {played, ports, e.noteId, t, static_cast<std::uint8_t>(ch), s.padAftertouchMode, 0};
            padPressurePending_ = true;
        }
    }
    endLocks(ending);
    midiFxOut(ports, audible);
    // A step's patch brings its own mix, so ours goes out again. After the notes: on a serial port each message holds
    // up the ones behind it, and a mix is not worth a late attack.
    if (patchedAt >= 0)
        sendMixer(scene, mask, ports, patchedAt);
    laneOut(scene, audible, ports, recallFrame);
}

notes::Attack MidiStage::attack(const notes::NoteEvent& e, int scene, model::TrackType type, double bpm) const noexcept
{
    if (type == model::TrackType::Deck)
    {
        // A cue number is absolute. Only recorded keys and their own start times participate.
        notes::Attack a;
        const int root = lockOr(e, LockSlot::MidiNote, -1);
        if (! model::isDeckCueKey(root) || lockOr(e, LockSlot::MidiVelocity, -1) == 0)
            return a;
        a.keys[0] = root;
        for (std::size_t i = 1; i < a.keys.size(); ++i)
        {
            const int shift = lockOr(e, kNoteLocks[i], 0);
            if (shift && model::isDeckCueKey(root + shift))
                a.keys[i] = root + shift;
        }
        a.velocity = e.velocity;
        a.own = ownNotes(e, e.velocity, bpm, sampleRate_);
        a.own.startOnly(a.keys);
        return a;
    }
    const auto& s = track(scene, e.track);
    int ticks = lockOr(e, LockSlot::Strum, s.strum);
    if ((! ticks && ! notes::hasOwnStarts(e.locks)) || e.absoluteNote >= 0 || e.source == notes::NoteSource::Midi)
        return {};
    if (type == model::TrackType::Plugin)
    {
        const auto keys = pitchesOf(e, s, false);
        auto own = ownNotes(e, e.velocity, bpm, sampleRate_);
        own.startOnly(keys);
        return {keys, own.apart ? 0 : ticks, e.velocity, 0, own};
    }
    auto play = notePlay(e, scene, bpm);
    // An explicit arpeggio uses separate gates on the monophonic profile.
    const bool arpeggio = ticks != 0 && type == model::TrackType::As1 && s.as1Profile && play.length > 0;
    const auto keys = arpeggio ? pitchesOf(e, s, false) : play.keys;
    play.own.startOnly(keys);
    if (play.own.apart)
    {
        ticks = 0; // the notes have starts of their own
        if (arpeggio)
            play.own.endAtNext(keys, static_cast<std::int32_t>(std::min<std::int64_t>(play.length, INT32_MAX)));
    }
    else if (arpeggio)
    {
        const int count = static_cast<int>(std::count_if(keys.begin(), keys.end(), [](int k) { return k >= 0; }));
        const int gap = notes::attackDelay(ticks, 1, count, sampleRate_), length = static_cast<int>(play.length);
        return {keys, ticks, play.velocity, count > 1 ? std::max(1, std::min(gap - 1, length)) : length, play.own};
    }
    return {keys, ticks, play.velocity, static_cast<int>(play.length), play.own};
}

MidiStage::NotePlay MidiStage::notePlay(const notes::NoteEvent& e, int scene, double bpm) const noexcept
{
    const auto& s = tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(e.track & kTracksMask)];
    const bool mono = s.as1Profile && engine_ != nullptr &&
                      engine_->router().settings(scene, e.track).type == model::TrackType::As1;
    NotePlay r;
    if (e.chordMember)
    {
        r.keys[0] = e.absoluteNote;
        r.velocity = e.velocity;
        r.length = e.memberLength;
        return r;
    }
    // A step explicitly locked to OFF plays no keys, including through MIDI FX. Only an unlocked
    // trigger can inherit track VELOCITY OFF and use the pad or step's own strength.
    const int locked = lockOr(e, LockSlot::MidiVelocity, -1);
    if (locked == 0)
        return r;
    const auto strip = overrides(engine_, e.track);
    const int vel = locked > 0 ? locked : strip.velocity >= 0 ? strip.velocity : s.velocity;
    r.velocity = e.memberVelocity > 0 ? e.memberVelocity : vel > 0 ? vel : (e.velocity > 0 ? e.velocity : 100);
    const float steps = lockOr(e, LockSlot::MidiLength, strip.length >= 0 ? strip.length : s.length);
    // Rounded down, as the steps' own frames are (Sequencer::framesForGate): one step's note never outlasts the step.
    const double sounds = model::musictime::soundingLength(static_cast<double>(steps), lateOf(e));
    r.length = std::max<std::int64_t>(1, static_cast<std::int64_t>(sounds * stepFrames(bpm, sampleRate_) + 1e-6));
    if (e.memberLength > 0)
        r.length = e.memberLength;
    r.keys = pitchesOf(e, s, mono);
    if (e.locks)
        r.own = ownNotes(e, r.velocity, bpm, sampleRate_);
    return r;
}

MidiStage::NotePlay MidiStage::stepPlay(const notes::NoteEvent& e, int scene, model::TrackType type) const noexcept
{
    if (type != model::TrackType::Plugin)
        return notePlay(e, scene, 0.0);
    NotePlay r;
    r.velocity = e.velocity;
    r.keys = pitchesOf(e, track(scene, e.track), false);
    return r;
}

const TxTrack& MidiStage::playingTrack(const notes::NoteEvent& e) const noexcept
{
    const int playing = engine_ != nullptr ? engine_->router().scene() : 0;
    return tracks_[static_cast<std::size_t>(playing & (base::kScenes - 1))][static_cast<std::size_t>(e.track & kTracksMask)];
}

bool MidiStage::playsSampleChord(const notes::NoteEvent& e) const noexcept
{
    return playingTrack(e).sampleChord || (e.locks && e.locks->has(static_cast<int>(LockSlot::Strum)));
}

notes::PluginPlay MidiStage::pluginPlay(const notes::NoteEvent& e) const noexcept
{
    const auto& s = playingTrack(e);
    notes::PluginPlay r;
    // TRACK SETTING VELOCITY OFF: every note at full velocity, whatever the pad, step or key played (the recorded
    // step keeps what was played, so turning it back ON brings the dynamics back), as a SAMPLE track does.
    const int played = e.memberVelocity > 0 ? e.memberVelocity : e.velocity;
    r.velocity = ! s.velocitySensitive ? 127 : (played > 0 ? played : 100); // lint-ok: full MIDI velocity
    r.keys = pitchesOf(e, s, false);
    // The common unlocked step already has empty per-key overrides.
    if (e.locks)
    {
        r.own = ownNotes(e, r.velocity, engine_ != nullptr ? engine_->context().bpm : 0.0, sampleRate_);
        if (! s.velocitySensitive)
            r.own.velocities = {};
    }
    if (e.memberLength > 0)
        r.own.lengths[0] = e.memberLength;
    r.strum = lockOr(e, LockSlot::Strum, s.strum);
    r.sampleChord = playsSampleChord(e);
    if (e.source == notes::NoteSource::Midi && e.gate) // a MIDI IN key: its own pitch, no chord
        std::fill(r.keys.begin() + 1, r.keys.end(), -1);
    return r;
}

// The MIDI FX stage's output for MIDI / AS-1 tracks (it ran in step 6): its notes on the track's channel and the unit's
// ports, timed in this block; a held note (a live note's chain output) sounds until its Off. Muted (STOP SOUND) and
// soloed-out tracks send nothing, echo tails included.
void MidiStage::midiFxOut(std::uint32_t ports, std::uint16_t audible) noexcept
{
    const auto& fx = engine_->midiFx();
    if (fx.routed() == 0 && numHeldFx_ == 0)
        return;
    const auto& router = engine_->router();
    const int scene = router.scene();
    for (const auto& ev : fx.outputs())
    {
        const int t = ev.track;
        if (ev.audition && (ev.audition != activeAudition_ || t != auditionTrack_))
            continue;
        if (! isNoteOut(router.settings(scene, t).type) || ! (audible >> t & 1u))
            continue;
        const std::int64_t at = blockStart_ + ev.off;
        if (ev.kind == notes::mfx::Off)
        {
            for (int i = 0; i < numHeldFx_; ++i)
                if (heldFx_[static_cast<std::size_t>(i)].id == ev.id)
                {
                    const auto h = heldFx_[static_cast<std::size_t>(i)];
                    heldFx_[static_cast<std::size_t>(i)] = heldFx_[static_cast<std::size_t>(--numHeldFx_)];
                    for (std::uint32_t m = h.ports, p = 0; m != 0; ++p, m >>= 1)
                        if (m & 1u)
                            outSched_.noteOff(static_cast<int>(p), h.channel, h.key, at);
                    break;
                }
            continue;
        }
        const int ch = (outChannel_[static_cast<std::size_t>(t)] - 1) & (kChannels - 1);
        const bool held = ev.len < 0;
        if (held && numHeldFx_ >= kMaxHeldFx)
            continue; // no room to remember its release: not played (never stuck)
        for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                outSched_.note(static_cast<int>(p), ch, ev.key, ev.vel, at, held ? kHeldFrames : ev.len, t, ev.audition);
        if (held)
            heldFx_[static_cast<std::size_t>(numHeldFx_++)] = {ev.id, ports, ev.key, static_cast<std::uint8_t>(ch),
                                                               static_cast<std::uint8_t>(t)};
    }
}

// A MIDI IN key on a MIDI / AS-1 track (MidiStage::keyboardNote): one note, the track's NOTE + the key's semitones
// (key − 60), at the key's velocity on the track's OUT channel, held until the key's Off ends exactly what was sent.
// The track's NOTE2–8, VELOCITY, LENGTH and CC values belong to its steps and pads; a key plays only what is played.
void MidiStage::keyboardOut(const notes::NoteEvent& e, int scene, std::uint32_t ports, std::int64_t at) noexcept
{
    // A track with MIDI FX sends no key's On from here: the chain takes the key as a held note (the same NOTE and
    // velocity, Engine::stepMidiFx) and midiFxOut sends what it plays. Every key's Off still comes here (trackOut).
    if (e.kind == notes::NoteKind::Off)
    {
        for (auto& k : keyOutput_)
            if (k.track == e.track && k.noteId == e.noteId)
            {
                for (std::uint32_t m = k.ports, p = 0; m != 0; ++p, m >>= 1)
                    if (m & 1u)
                        outSched_.noteOff(static_cast<int>(p), k.channel, k.note, at);
                k = {};
                --numKeyOutputs_;
            }
        return;
    }
    if (e.kind != notes::NoteKind::On)
        return;
    const int t = e.track;
    const auto& s = tracks_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(t)];
    const int note = e.absoluteNote >= 0 ? e.absoluteNote : s.notes[0] + e.semitones;
    if (note < 0 || note > 127) // lint-ok: the MIDI note range
        return;
    // Not sent when its Off could not be kept (the router's pairing limit rules a full table out): never a hung note.
    const auto slot =
        std::find_if(keyOutput_.begin(), keyOutput_.end(), [](const KeyOutput& k) { return k.track < 0; });
    if (slot == keyOutput_.end())
        return;
    const int ch = (outChannel_[static_cast<std::size_t>(t)] - 1) & (kChannels - 1);
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
        if (m & 1u)
            outSched_.note(static_cast<int>(p), ch, note, e.velocity, at, kHeldFrames, t);
    ++numKeyOutputs_;
    *slot = {e.noteId, t, static_cast<std::uint8_t>(ch), static_cast<std::uint8_t>(note), ports};
}

void MidiStage::endKeyboardOut(int track, bool send) noexcept
{
    if (numKeyOutputs_ == 0)
        return;
    for (auto& k : keyOutput_)
    {
        if (k.track < 0 || (track >= 0 && k.track != track))
            continue;
        for (std::uint32_t m = send ? k.ports : 0u, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                outSched_.noteOff(static_cast<int>(p), k.channel, k.note, blockStart_);
        k = {};
        --numKeyOutputs_;
    }
}

// The feedback guard's marks: every Control Change and Note On queued in this block (tracks, pads, keys, mixer, bank).
void MidiStage::markSent() noexcept
{
    const MidiOutEvent* m = outSched_.pendingBegin();
    for (int i = 0, n = outSched_.pendingCount(); i < n; ++i, ++m)
    {
        const int type = m->bytes[0] & 0xF0, ch = channelOf(m->bytes[0]);
        if (type == 0xB0)
            echo_.mark(EchoGuard::Kind::Cc, ch, m->bytes[1], m->bytes[2], m->frame);
        else if (type == 0x90 && m->bytes[2] != 0)
            echo_.mark(EchoGuard::Kind::NoteOn, ch, m->bytes[1], m->bytes[2], m->frame);
    }
}

// Ends every held MIDI FX note now (no output, OUT NOTE/CC off): midiFxOut no longer runs to pass their keys' Offs.
void MidiStage::endAllHeldFx() noexcept
{
    for (int i = 0; i < numHeldFx_; ++i)
    {
        const auto& h = heldFx_[static_cast<std::size_t>(i)];
        for (std::uint32_t m = h.ports, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                outSched_.noteOff(static_cast<int>(p), h.channel, h.key, blockStart_);
    }
    numHeldFx_ = 0;
}

// Ends the held MIDI FX notes of a live note (its noteId) whose Off the chain will not see.
void MidiStage::endHeldFx(std::uint32_t id, std::int64_t at) noexcept
{
    for (int i = numHeldFx_ - 1; i >= 0; --i)
    {
        const auto h = heldFx_[static_cast<std::size_t>(i)];
        if (h.id != id)
            continue;
        for (std::uint32_t m = h.ports, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                outSched_.noteOff(static_cast<int>(p), h.channel, h.key, at);
        heldFx_[static_cast<std::size_t>(i)] = heldFx_[static_cast<std::size_t>(--numHeldFx_)];
    }
}

// MOTION RECORD lanes of MIDI rows between triggers (ported from tristantinus's SP-16 APP, its own design: a recorded
// controller move plays back by itself, a CC sweep over a held note is heard): a row's lane value is sent when it
// changes, at most once per lane slot (1/8 step) and once per kLiveCcIntervalS (the pace of the MIDI mixer's live
// values), only while the row is ACTIVE and its page not bypassed (as at a trigger), never over the step lock of the
// track's sounding note, and nothing for a track without such lanes. Lanes OFF, taken over or being recorded are not
// in MotionPlayer::midiRows; when a lane comes back its value is sent at once. Nothing is sent when a lane ends (the
// synth keeps the last value; the next trigger sends the stored one).
void MidiStage::laneOut(int scene, std::uint16_t tracks, std::uint32_t ports, std::int64_t at) noexcept
{
    const auto& motion = engine_->motion();
    const int slot = motion.slot();
    const bool due = at >= nextLaneFrame_;
    bool sent = false;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        if (! (tracks & (1u << t)))
        {
            stripRows_[ti] = laneValid_[ti] = 0;
            continue;
        }
        const auto strip = overrides(engine_, t);
        const auto lanes = motion.midiRows(t);
        // Restore the live lane, or the stored value, once on lift. Respect the same output budget as motion.
        const auto returning = stripRows_[ti] & ~strip.rows;
        const auto rows = lanes | strip.rows | returning;
        laneValid_[ti] &= rows;
        if (! rows || ! due)
            continue;
        stripRows_[ti] = strip.rows;
        const auto& s = tracks_[static_cast<std::size_t>(scene)][ti];
        const int ch = (outChannel_[ti] - 1) & (kChannels - 1);
        const bool padPressure = std::any_of(padOutput_.begin(), padOutput_.end(), [t](const PadOutput& pad) {
            return pad.track == t && pad.mode == kChannelPressure;
        });
        for (std::uint32_t left = rows & ~lockedRows_[ti]; left != 0; left &= left - 1u)
        {
            const int r = std::countr_zero(left);
            const auto bit = 1u << r;
            const int value = (strip.rows & bit) ? strip.values[static_cast<std::size_t>(r)]
                              : (lanes & bit)    ? motion.midiRowValue(t, r)
                                                 : storedRow(s, r);
            auto& last = laneSent_[ti][static_cast<std::size_t>(r)];
            if (! (returning & bit) && (laneValid_[ti] & bit) &&
                (last.value == value || (! (strip.rows & bit) && last.slot == slot)))
                continue;
            if (r == kRowPb)
            {
                if (s.cc1Bypass || ! s.pitchBendActive)
                    continue;
                sendCc(ports, ch, kCcPb, value + kBendCentre, at);
            }
            else if (r == kRowAt)
            {
                if (s.cc1Bypass || ! s.aftertouchActive || padPressure)
                    continue;
                sendCc(ports, ch, kCcAt, value, at);
            }
            else if (r < kRowExtra)
            {
                const int i = r - kRowCc;
                const auto si = static_cast<std::size_t>(i);
                if (! s.ccActive[si] || (i < 4 ? s.cc1Bypass : s.cc2Bypass))
                    continue;
                sendCc(ports, ch, s.ccNumber[si], value, at);
            }
            else
            {
                const auto page = static_cast<std::size_t>((r - kRowExtra) / base::kKnobs);
                const auto k = static_cast<std::size_t>((r - kRowExtra) % base::kKnobs);
                if (page >= s.extraCc.size() || k >= s.extraCc[page].size() || s.extraCcBypass[page] ||
                    ! s.extraCc[page][k].active)
                    continue;
                auto control = s.extraCc[page][k];
                control.value = static_cast<std::uint16_t>(value);
                sendControl(ports, ch, control, at);
            }
            last = {static_cast<std::int16_t>(value), slot};
            laneValid_[ti] |= 1u << r;
            sent = true;
        }
    }
    if (sent)
        nextLaneFrame_ = at + static_cast<std::int64_t>(std::ceil(sampleRate_ * kLiveCcIntervalS));
}

void MidiStage::recordScalePadHits(const BlockContext& ctx, std::uint16_t sampleScaleHits) noexcept
{
    const auto& router = engine_->router();
    const auto& pads = router.padState();
    const int scene = router.scene(), track = pads.selected;
    const auto& settings = router.settings(scene, track);
    const bool sample = settings.type == model::TrackType::Sample;
    const bool plugin = settings.type == model::TrackType::Plugin;
    if (pads.mode != notes::PadMode::Scale || (! sample && ! plugin && ! isNoteOut(settings.type)))
    {
        if (scalePadHits_.track >= 0)
            scalePadHits_ = {};
        return;
    }

    const auto& link = engine_->touchArp().padScale();
    // Use a separate range of scale IDs to invalidate stale sequencer flashes on a link change.
    const int scaleType = link ? model::scales::kDrumMap + 1 + link->scale
                               : sample ? settings.scaleType : settings.midiScaleType;
    const int root = link ? link->root : sample ? settings.keyShift : settings.midiRoot;
    const int window = sample ? settings.window : settings.midiWindow;
    const int degreeOffset = sample ? 0 : settings.midiDegreeOffset;
    if (scalePadHits_.track != track || scalePadHits_.scene != scene || scalePadHits_.trackType != settings.type ||
        scalePadHits_.scaleType != scaleType || scalePadHits_.root != root || scalePadHits_.window != window ||
        scalePadHits_.degreeOffset != degreeOffset)
        scalePadHits_ = {{}, scene, track, scaleType, root, window, degreeOffset, settings.type};

    if (sample)
    {
        for (auto mask = sampleScaleHits; mask != 0; mask &= static_cast<std::uint16_t>(mask - 1u))
            scalePadHits_.blocks[static_cast<std::size_t>(__builtin_ctz(mask))] = ctx.blockIndex + 1;
        return;
    }

    constexpr int kKeysPerWord = 64;
    std::array<std::uint64_t, 2> keys {};
    const auto& tx = this->track(scene, track);
    for (const auto& e : router.blockEvents())
    {
        if (e.track != track || (e.kind != notes::NoteKind::On && e.kind != notes::NoteKind::Half) ||
            (e.source != notes::NoteSource::Sequencer && e.source != notes::NoteSource::Retrigger))
            continue;
        if (! plugin && lockOr(e, LockSlot::MidiVelocity, -1) == 0) // a plug-in's notes do not read this lock
            continue;
        for (const int note : pitchesOf(e, tx, tx.as1Profile && settings.type == model::TrackType::As1))
            if (note >= 0)
                keys[static_cast<std::size_t>(note / kKeysPerWord)] |= std::uint64_t {1} << (note % kKeysPerWord);
    }
    if (keys[0] == 0 && keys[1] == 0)
        return;
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        const int note = link ? engine_->touchArp().padKey(pad) : notes::midiScalePadNote(settings, pad);
        if (note >= model::scales::kDrumOff)
            continue;
        if ((keys[static_cast<std::size_t>(note / kKeysPerWord)] >> (note % kKeysPerWord) & 1u) != 0)
            scalePadHits_.blocks[static_cast<std::size_t>(pad)] = ctx.blockIndex + 1;
    }
}

void MidiStage::sendPolyPressure(const PadOutput& pad, std::uint32_t ports, std::uint8_t value,
                                 std::int64_t at) noexcept
{
    for (int key : pad.keys)
        for (int port = 0; key >= 0 && port < kMaxPorts; ++port)
            if (((ports & pad.ports) >> port & 1u) != 0 && outSched_.sounding(port, pad.channel, key))
                outSched_.message(port, static_cast<std::uint8_t>(0xA0 | pad.channel), static_cast<std::uint8_t>(key),
                                  value, 3, at);
}

// AT ATTACK / AT RELEASE on the pad pressure sent (own design): each pad's value eases toward its pressure once per
// block (PressureFollow::ease); a lifted pad eases back to 0 on its keys still sounding, then ends. Only pads that took
// an event while the times were set ease: with both times OFF / AUTO every value is sent as it arrives (trackOut).
void MidiStage::easePadPressure(std::uint32_t ports) noexcept
{
    const auto& follow = engine_->pressureFollow();
    const bool eases = follow.eases();
    padPressurePending_ = false;
    for (auto& pad : padOutput_)
    {
        if (pad.track < 0)
            continue;
        padPressurePending_ = true;
        const auto target = static_cast<float>(pad.target);
        if (! pad.lifted && pad.level == target)
            continue;
        pad.level = eases ? follow.ease(pad.level, target) : target;
        const auto value = static_cast<std::uint8_t>(std::lround(pad.level));
        if (value != pad.pressure && pad.mode == kPolyPressure)
            sendPolyPressure(pad, ports, value, blockStart_);
        pad.pressure = value;
        if (pad.lifted && pad.level <= 0.0f)
            pad = {};
    }
}

void MidiStage::publishPadChannelPressure(std::uint32_t ports) noexcept
{
    decltype(padChannelPressure_) next {};
    if (out_[static_cast<std::size_t>(Enable::NoteCc)])
        for (const auto& pad : padOutput_)
        {
            if (pad.mode != kChannelPressure || pad.pressure == 0)
                continue;
            for (int p = 0; p < kMaxPorts; ++p)
            {
                if (((ports & pad.ports) >> p & 1u) == 0)
                    continue;
                for (int key : pad.keys)
                    if (key >= 0 && outSched_.sounding(p, pad.channel, key))
                        next[static_cast<std::size_t>(p)][pad.channel] =
                            std::max(next[static_cast<std::size_t>(p)][pad.channel], pad.pressure);
            }
        }
    if (next == padChannelPressure_)
        return;
    for (std::size_t p = 0; p < next.size(); ++p)
        for (std::size_t ch = 0; ch < next[p].size(); ++ch)
            if (next[p][ch] != padChannelPressure_[p][ch] && (ports >> p & 1u) != 0)
                sendCc(1u << p, static_cast<int>(ch), kCcAt, next[p][ch], blockStart_);
    padChannelPressure_ = next;
}

void MidiStage::processOut(const BlockContext& ctx, std::uint16_t sampleScaleHits) noexcept
{
    if (engine_ == nullptr)
        return;
    const auto dropped = outSched_.dropped();
    outSched_.beginBlock(blockStart_);
    programPorts_ &= ~changedPorts_;
    for (auto ports = changedPorts_; ports != 0; ports &= ports - 1)
    {
        // A port change (found by processIn, which ends the port's keyboard notes) ends that port's sounding notes.
        const auto p = static_cast<std::size_t>(std::countr_zero(ports));
        outSched_.allNotesOff(static_cast<int>(p));
        outSched_.forgetPortActivity(static_cast<int>(p));
        outSched_.forgetPrograms(static_cast<int>(p));
        padChannelPressure_[p].fill(0);
        for (auto& pad : padOutput_)
            pad.ports &= ~(1u << p);
        for (auto& key : keyOutput_)
            key.ports &= ~(1u << p);
        for (auto& track : mixerSent_)
            for (auto& control : track)
                control.ports &= ~(1u << p);
        for (auto& ch : ccCache_[p])
            ch.fill(-1);
    }
    xyMidi_.refresh |= changedPorts_;
    padMidi_.refresh |= changedPorts_;
    changedPorts_ = 0;
    auto& ts = engine_->transport();
    const auto& tr = ts.transport();
    if (ctx.stoppedThisBlock || ts.hardStopThisBlock() || tr.restartedThisBlock())
    {
        outSched_.allNotesOff(); // the hanging-note guard: stop (a restart stopped too)
        activeAudition_ = 0;
        auditionTrack_ = -1;
        padOutput_ = {};
        endKeyboardOut(-1, false);
        numHeldFx_ = 0;
        lockedRows_ = {};
    }
    const std::uint32_t ports = unitOut_ & (kMaxPorts < 32 ? (1u << kMaxPorts) - 1u : ~0u);
    const auto& arp = engine_->touchArp();
    if (arp.cut() || loadingPrograms_ || ! out_[static_cast<std::size_t>(Enable::NoteCc)])
        outSched_.endStrip(blockStart_);
    // The clock and transport first: a patch or a burst of controllers at a start must not hold up Start and the ticks.
    const ClockOutSettings s{out_[static_cast<std::size_t>(Enable::Clock)],
                             out_[static_cast<std::size_t>(Enable::StartStop)],
                             out_[static_cast<std::size_t>(Enable::SongPosition)], clockWhileStopped_};
    const double from = ctx.startedThisBlock ? tr.startPpq() : ctx.ppqStart;
    const auto spp16 = static_cast<std::int64_t>(std::llround(from * 4.0));
    const ClockOutEdges edges{ts.locatedThisBlock(), tr.startFrame(), tr.startPpq(), tr.restartedThisBlock(),
                              ctx.stoppedThisBlock ? stopBack_ : 0};
    stopBack_ = 0;
    // The transport only applies external tempo corrections while moving. A stopped master can still send clock.
    auto clockCtx = ctx;
    if (! ctx.playing && s.clock && s.whileStopped && following_ && follower_.locked())
        clockCtx.bpm = follower_.tempo();
    clockOut_.process(clockCtx, s, ports, blockStart_, tr.ppqPerFrame(), edges, spp16, outSched_);
    performanceOut(ctx, ports & hub_.outputMask());
    trackOut(ctx, ports);
    if (arp.fired() && ! arp.plugin() && ! loadingPrograms_ && out_[static_cast<std::size_t>(Enable::NoteCc)])
    {
        const auto& hit = arp.hit();
        const auto at = blockStart_ + hit.off;
        outSched_.endStrip(at);
        if (audibleNoteMask_ & (1u << hit.track))
        {
            const int ch = (outChannel_[hit.track] - 1) & (kChannels - 1);
            for (auto mask = ports & hub_.outputMask(); mask; mask &= mask - 1)
                outSched_.stripNote(std::countr_zero(mask), ch, hit.key, hit.vel, at, hit.len, hit.track);
        }
    }
    recordScalePadHits(ctx, sampleScaleHits); // show sequenced notes even when external MIDI output is disabled
    if (padPressurePending_)
    {
        // A lift, choke or stop may already have cleared the pads. Publish their last zero before sleeping.
        easePadPressure(ports);
        publishPadChannelPressure(ports);
    }
    markSent();
    outSched_.endBlock();
    if (const auto failed = outSched_.failedPorts())
    {
        xyMidi_.refresh |= failed;
        padMidi_.refresh |= failed;
        if (mixerActive_)
            for (auto& track : mixerSent_)
                for (auto& control : track)
                    control.ports &= ~failed;
    }
    if (outSched_.dropped() != dropped && ccResend_ == CcResend::OnChange)
        setCcResend(ccResend_); // a later trigger must retry values whose messages could not be queued
}
} // namespace engine::midi_rt
