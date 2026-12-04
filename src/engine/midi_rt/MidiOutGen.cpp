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
constexpr std::uint8_t kChannelPressure = 1, kPolyPressure = 2;
constexpr std::array<LockSlot, kCcSlots> kCcLocks {LockSlot::Cc1P3, LockSlot::Cc1P4, LockSlot::Cc1P5, LockSlot::Cc1P6,
                                                   LockSlot::Cc2P1, LockSlot::Cc2P2, LockSlot::Cc2P3, LockSlot::Cc2P4,
                                                   LockSlot::Cc2P5, LockSlot::Cc2P6};
// The MOTION RECORD rows (engine::mod::midiMotionRow order): PITCH BEND, AFTER TOUCH, the CC slots, then CC3 / CC4.
constexpr int kRowPb = 0, kRowAt = 1, kRowCc = 2, kRowExtra = kRowCc + kCcSlots;
static_assert(kRowExtra + 2 * base::kKnobs == mod::kMidiMotionRows);
constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteLocks {LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3,
                                                                    LockSlot::Note4};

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
bool isNoteOut(model::TrackType t) noexcept { return t == model::TrackType::Midi || t == model::TrackType::As1; }

std::array<int, base::kMidiNotesPerStep> pitchesOf(const notes::NoteEvent& e, const TxTrack& track, bool mono) noexcept
{
    if (e.drumNote >= 0)
        return {e.drumNote, -1, -1, -1};
    const int root = lockOr(e, LockSlot::MidiNote, static_cast<int>(track.notes[0])) + e.semitones;
    const int count = mono ? kAs1Tx.maxNotes : kGenericTx.maxNotes;
    std::array<int, base::kMidiNotesPerStep> pitches {-1, -1, -1, -1};
    for (int i = 0; i < count; ++i)
    {
        const auto index = static_cast<std::size_t>(i);
        const int offset = i == 0 ? 0 : lockOr(e, kNoteLocks[index], static_cast<int>(track.notes[index]));
        if (i > 0 && offset == 0)
            continue; // NOTE2–4 OFF
        const int note = root + offset;
        if (note >= 0 && note <= 127 && std::find(pitches.begin(), pitches.end(), note) == pitches.end())
            pitches[index] = note;
    }
    return pitches;
}
} // namespace

void MidiStage::send(std::uint32_t ports, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size,
                     std::int64_t at) noexcept
{
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
        if (m & 1u)
            outSched_.message(static_cast<int>(p), b0, b1, b2, size, at);
}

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

void MidiStage::sendBankProgram(int scene, std::uint16_t mask, std::uint32_t ports) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (! (mask >> t & 1u))
            continue;
        const auto& s = tracks_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(t)];
        const auto ch = static_cast<std::uint8_t>((outChannel_[static_cast<std::size_t>(t)] - 1) & (kChannels - 1));
        const bool as1 = engine_->router().settings(scene, t).type == model::TrackType::As1;
        const TxProfile& prof = as1 ? kAs1Tx : kGenericTx;
        const auto cc = static_cast<std::uint8_t>(0xB0 | ch);
        for (int i = 0; i < prof.numPreamble; ++i)
            send(ports, cc, prof.preamble[static_cast<std::size_t>(i)][0], prof.preamble[static_cast<std::size_t>(i)][1], 3,
                 blockStart_);
        send(ports, cc, 0, s.bankMsb, 3, blockStart_);
        send(ports, cc, 32, s.bankLsb, 3, blockStart_); // lint-ok: CC 32 = bank select LSB
        send(ports, static_cast<std::uint8_t>(0xC0 | ch), s.program, 0, 2, blockStart_);
    }
}

void MidiStage::sendMixer(int scene, std::uint16_t tracks, std::uint32_t ports) noexcept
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
                if (outSched_.controllerGroup(static_cast<int>(p), channel, {&message, 1}, blockStart_))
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
    std::uint16_t mask = 0, mono = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto type = router.settings(scene, t).type;
        if (isNoteOut(type))
            mask = static_cast<std::uint16_t>(mask | (1u << t));
        if (type == model::TrackType::As1)
            mono = static_cast<std::uint16_t>(mono | (1u << t));
    }
    // STOP SOUND and solo exclusions gate external instruments just as they gate the audio strips.
    // STOP STEPS is handled by the note router and still allows live pads.
    const auto audible = static_cast<std::uint16_t>(mask & engine_->mixer().audibleMask());
    const auto ended = static_cast<std::uint16_t>(audibleNoteMask_ & ~audible);
    for (std::uint32_t left = ended, t = 0; left != 0; ++t, left >>= 1)
        if (left & 1u)
            outSched_.trackNotesOff(static_cast<int>(t));
    if (ended != 0)
        for (auto& pad : padOutput_)
            if (pad.track >= 0 && ((ended >> pad.track) & 1u) != 0)
                pad = {};
    audibleNoteMask_ = audible;
    if (ports == 0 || mask == 0)
    {
        if (mixerActive_)
            mixerSent_ = {};
        mixerActive_ = false;
        return;
    }

    // BANK / PROGRAM: on a scene change, the first Start, and on request (popup, type change, project load). Not
    // gated by OUT NOTE/CC (plan §9.5; to confirm on the unit, §17).
    const bool sceneChanged = scene != lastScene_;
    lastScene_ = scene;
    const bool firstStart = ctx.startedThisBlock && ! startedOnce_;
    if (ctx.startedThisBlock)
        startedOnce_ = true;
    if (sceneChanged || ctx.startedThisBlock)
        setCcResend(ccResend_); // the ON CHANGE cache starts over
    if (sceneChanged || firstStart || bankPending_)
    {
        if (bankPending_)
            mixerSent_ = {}; // a project load or explicit program recall restores its external mix
        nextMixerFrame_ = blockStart_;
        bankPending_ = false;
        sendBankProgram(scene, mask, ports);
    }
    if (! out_[static_cast<std::size_t>(Enable::NoteCc)]) // OUT NOTE/CC (A.1)
        return;

    mixerActive_ = true;
    sendMixer(scene, mask, ports);
    const double framesPerStep = 0.25 * 60.0 / (ctx.bpm > 0.0 ? ctx.bpm : 120.0) * sampleRate_;
    for (const auto& e : router.blockEvents())
    {
        const int t = e.track;
        if (! (audible >> t & 1u))
            continue;
        if (e.kind == notes::NoteKind::AllOff || e.kind == notes::NoteKind::Choke)
        {
            lockedRows_[static_cast<std::size_t>(t)] = 0;
            outSched_.trackNotesOff(t);
            for (auto& pad : padOutput_)
                if (pad.track == t)
                    pad = {};
            continue;
        }
        auto* pad = e.source == notes::NoteSource::Pad && e.pad >= 0 && e.pad < base::kPads
                        ? &padOutput_[static_cast<std::size_t>(e.pad)] : nullptr;
        const std::int64_t at = blockStart_ + e.frame;
        if (pad != nullptr && pad->noteId == e.noteId &&
            (e.kind == notes::NoteKind::Pressure || e.kind == notes::NoteKind::Off))
        {
            const auto pressure = e.kind == notes::NoteKind::Pressure ? e.velocity : std::uint8_t{0};
            if (pad->mode == kPolyPressure && pressure != pad->pressure)
                for (int key : pad->keys)
                    for (int port = 0; key >= 0 && port < kMaxPorts; ++port)
                        if (((ports & pad->ports) >> port & 1u) != 0 && outSched_.sounding(port, pad->channel, key))
                            outSched_.message(port, static_cast<std::uint8_t>(0xA0 | pad->channel),
                                              static_cast<std::uint8_t>(key), pressure, 3, at);
            pad->pressure = pressure;
            if (e.kind == notes::NoteKind::Off)
                *pad = {};
            continue;
        }
        if (e.kind != notes::NoteKind::On && e.kind != notes::NoteKind::Half)
            continue; // Off: the LENGTH gate ends the note (the sequencer's gate has the same length)
        const auto& s = tracks_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(t)];
        const int ch = (outChannel_[static_cast<std::size_t>(t)] - 1) & (kChannels - 1);
        // CC1 / CC2 (A p.51: "sent when pressing pads of a MIDI track or triggered by a sequence"): the ACTIVE values,
        // unless bypassed, just before the trigger's notes. CC1 P1 / P2 are pitch bend and aftertouch.
        // A MOTION RECORD lane of the row (engine::mod::MotionPlayer) plays in the stored value's place; a step lock of
        // the row wins on its note (laneOut leaves the row alone until the track's next note).
        const auto ti = static_cast<std::size_t>(t);
        const auto& motion = engine_->motion();
        const std::uint32_t lanes = motion.midiRows(t);
        std::uint32_t locked = 0;
        const auto laneOr = [&](int row, int stored) noexcept {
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
        lockedRows_[ti] = locked;
        int vel = lockOr(e, LockSlot::MidiVelocity, static_cast<int>(s.velocity));
        vel = vel > 0 ? vel : (e.velocity > 0 ? e.velocity : 100); // OFF = the pad / step velocity
        const float steps = lockOr(e, LockSlot::MidiLength, s.length);
        const auto length = static_cast<std::int64_t>(std::llround(static_cast<double>(steps) * framesPerStep));
        const auto played = pitchesOf(e, s, (mono >> t & 1u) != 0);
        for (const int note : played)
            if (note >= 0)
                for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
                    if (m & 1u)
                        outSched_.note(static_cast<int>(p), ch, note, vel, at, length, t);
        if (pad != nullptr)
            *pad = {played, ports, e.noteId, t, static_cast<std::uint8_t>(ch), s.padAftertouchMode, 0};
    }
    laneOut(scene, audible, ports);
}

// MOTION RECORD lanes of MIDI rows between triggers (ported from tristantinus's SP-16 APP, its own design: a recorded
// controller move plays back by itself, a CC sweep over a held note is heard): a row's lane value is sent when it
// changes, at most once per lane slot (1/8 step) and once per kLiveCcIntervalS (the pace of the MIDI mixer's live
// values), only while the row is ACTIVE and its page not bypassed (as at a trigger), never over the step lock of the
// track's sounding note, and nothing for a track without such lanes. Lanes OFF, taken over or being recorded are not
// in MotionPlayer::midiRows; when a lane comes back its value is sent at once. Nothing is sent when a lane ends (the
// synth keeps the last value; the next trigger sends the stored one).
void MidiStage::laneOut(int scene, std::uint16_t tracks, std::uint32_t ports) noexcept
{
    const auto& motion = engine_->motion();
    const int slot = motion.slot();
    const bool due = blockStart_ >= nextLaneFrame_;
    bool sent = false;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const std::uint32_t rows = (tracks >> t & 1u) != 0 ? motion.midiRows(t) : 0u;
        laneValid_[ti] &= rows;
        if (rows == 0 || ! due)
            continue;
        const auto& s = tracks_[static_cast<std::size_t>(scene)][ti];
        const int ch = (outChannel_[ti] - 1) & (kChannels - 1);
        const bool padPressure = std::any_of(padOutput_.begin(), padOutput_.end(), [t](const PadOutput& pad) {
            return pad.track == t && pad.mode == kChannelPressure;
        });
        for (std::uint32_t left = rows & ~lockedRows_[ti]; left != 0; left &= left - 1u)
        {
            const int r = std::countr_zero(left);
            const int value = motion.midiRowValue(t, r);
            auto& last = laneSent_[ti][static_cast<std::size_t>(r)];
            if ((laneValid_[ti] >> r & 1u) != 0 && (last.value == value || last.slot == slot))
                continue;
            if (r == kRowPb)
            {
                if (s.cc1Bypass || ! s.pitchBendActive)
                    continue;
                sendCc(ports, ch, kCcPb, value + kBendCentre, blockStart_);
            }
            else if (r == kRowAt)
            {
                if (s.cc1Bypass || ! s.aftertouchActive || padPressure)
                    continue;
                sendCc(ports, ch, kCcAt, value, blockStart_);
            }
            else if (r < kRowExtra)
            {
                const int i = r - kRowCc;
                const auto si = static_cast<std::size_t>(i);
                if (! s.ccActive[si] || (i < 4 ? s.cc1Bypass : s.cc2Bypass))
                    continue;
                sendCc(ports, ch, s.ccNumber[si], value, blockStart_);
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
                sendControl(ports, ch, control, blockStart_);
            }
            last = {static_cast<std::int16_t>(value), slot};
            laneValid_[ti] |= 1u << r;
            sent = true;
        }
    }
    if (sent)
        nextLaneFrame_ = blockStart_ + static_cast<std::int64_t>(std::ceil(sampleRate_ * kLiveCcIntervalS));
}

void MidiStage::recordScalePadHits(const BlockContext& ctx, std::uint16_t sampleScaleHits) noexcept
{
    const auto& router = engine_->router();
    const auto& pads = router.padState();
    const int scene = router.scene(), track = pads.selected;
    const auto& settings = router.settings(scene, track);
    const bool sample = settings.type == model::TrackType::Sample;
    if (pads.mode != notes::PadMode::Scale || (! sample && ! isNoteOut(settings.type)))
    {
        if (scalePadHits_.track >= 0)
            scalePadHits_ = {};
        return;
    }

    const int scaleType = sample ? settings.scaleType : settings.midiScaleType;
    const int root = sample ? settings.keyShift : settings.midiRoot;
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
        for (const int note : pitchesOf(e, tx, settings.type == model::TrackType::As1))
            if (note >= 0)
                keys[static_cast<std::size_t>(note / kKeysPerWord)] |= std::uint64_t {1} << (note % kKeysPerWord);
    }
    if (keys[0] == 0 && keys[1] == 0)
        return;
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        const int note = notes::midiScalePadNote(settings, pad);
        if (note >= model::scales::kDrumOff)
            continue;
        if ((keys[static_cast<std::size_t>(note / kKeysPerWord)] >> (note % kKeysPerWord) & 1u) != 0)
            scalePadHits_.blocks[static_cast<std::size_t>(pad)] = ctx.blockIndex + 1;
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
    for (int p = 0; p < kMaxPorts; ++p) // a port change ends that port's sounding notes
    {
        const std::uint32_t g = hub_.generation(p);
        if (g != generation_[static_cast<std::size_t>(p)])
        {
            generation_[static_cast<std::size_t>(p)] = g;
            outSched_.allNotesOff(p);
            outSched_.forgetPortActivity(p);
            padChannelPressure_[static_cast<std::size_t>(p)].fill(0);
            for (auto& pad : padOutput_)
                pad.ports &= ~(1u << p);
            for (auto& track : mixerSent_)
                for (auto& control : track)
                    control.ports &= ~(1u << p);
            for (auto& ch : ccCache_[static_cast<std::size_t>(p)])
                ch.fill(-1);
        }
    }
    auto& ts = engine_->transport();
    const auto& tr = ts.transport();
    if (ctx.stoppedThisBlock || ts.hardStopThisBlock() || tr.restartedThisBlock())
    {
        outSched_.allNotesOff(); // the hanging-note guard: stop (a restart stopped too)
        padOutput_ = {};
        lockedRows_ = {};
    }
    const std::uint32_t ports = unitOut_ & (kMaxPorts < 32 ? (1u << kMaxPorts) - 1u : ~0u);
    trackOut(ctx, ports);
    recordScalePadHits(ctx, sampleScaleHits); // show sequenced notes even when external MIDI output is disabled
    publishPadChannelPressure(ports);
    const ClockOutSettings s {out_[static_cast<std::size_t>(Enable::Clock)], out_[static_cast<std::size_t>(Enable::StartStop)],
                              out_[static_cast<std::size_t>(Enable::SongPosition)], clockWhileStopped_};
    const double at = ctx.startedThisBlock ? tr.startPpq() : ctx.ppqStart;
    const auto spp16 = static_cast<std::int64_t>(std::llround(at * 4.0));
    const ClockOutEdges edges {ts.locatedThisBlock(), tr.startFrame(), tr.startPpq(), tr.restartedThisBlock()};
    clockOut_.process(ctx, s, ports, blockStart_, tr.ppqPerFrame(), edges, spp16, outSched_);
    outSched_.endBlock();
    if (const auto failed = outSched_.failedPorts(); failed && mixerActive_)
        for (auto& track : mixerSent_)
            for (auto& control : track)
                control.ports &= ~failed;
    if (outSched_.dropped() != dropped && ccResend_ == CcResend::OnChange)
        setCcResend(ccResend_); // a later trigger must retry values whose messages could not be queued
}
} // namespace engine::midi_rt
