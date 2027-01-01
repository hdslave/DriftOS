#include "engine/notes/NoteRouter.h"
#include "engine/notes/TouchArp.h"

#include "base/SmallObject.h"
#include "engine/ExchangeBits.h"
#include "engine/mix/Mixer.h"
#include "engine/voice/SlicePadLocks.h"

#include <algorithm>

#include <cmath>
#include <limits>

namespace engine::notes
{
namespace
{
std::int8_t clampSemis(int s) noexcept { return static_cast<std::int8_t>(s < -127 ? -127 : (s > 127 ? 127 : s)); }
// A step's own semitones and what its track adds as it plays: a PLUGIN track's PITCH lock and TRANSPOSE.
std::int8_t stepSemitones(const NoteEvent& e, const TrackSettings& ts, bool ownTranspose) noexcept
{
    auto semitones = e.semitones;
    float pitch = 0.0f;
    if (ts.type == TrackType::Plugin && e.locks != nullptr && e.locks->values != nullptr &&
        e.locks->get(kLockSlotPitch, pitch))
        semitones = clampSemis(semitones + static_cast<int>(std::lround(pitch)));
    return ownTranspose ? semitones : clampSemis(semitones + ts.transpose);
}

constexpr std::uint64_t kMixerLockSlots = 1u << mix::kLockVolume | 1u << mix::kLockPan | 1u << mix::kLockSend
                                          | 1u << mix::kLockMute;

bool isHit(NoteKind k) noexcept { return k == NoteKind::On || k == NoteKind::Half; }
bool isLive(NoteSource s) noexcept { return s == NoteSource::Pad || s == NoteSource::Midi; }
} // namespace

NoteRouter::NoteRouter() noexcept = default;

void NoteRouter::prepare()
{
    heldPads_.fill(HeldPad {});
    heldMidi_.fill(HeldMidi {});
    stepNotes_.fill(StepNote {});
    nextStepNote_ = numStepNotes_ = 0;
    pressuredMidi_ = 0;
    retryMidiOffs_ = false;
    latch_.fill(kNoNote);
    numEvents_ = numApplied_ = 0;
    performanceCount_ = 0;
    changedPreview_ = false;
    previewFrames_ = 0;
    strum_.reset();
}

void NoteRouter::attach(TrackSinks* sinks, mix::Mixer* mixer) noexcept
{
    sinks_ = sinks;
    mixer_ = mixer;
    heldPads_.fill(HeldPad {});
}

std::int32_t NoteRouter::newNoteId() noexcept
{
    if (nextId_ < 0 || nextId_ == std::numeric_limits<std::int32_t>::max())
        nextId_ = 0; // wrap before the increment, keeping kNoNote reserved
    return ++nextId_;
}

bool NoteRouter::push(const NoteEvent& e) noexcept
{
    if (e.track >= kTracks)
        return true; // nothing to route: consumed
    if (numEvents_ == kMaxEvents)
    {
        ++dropped_;
        return false;
    }
    NoteEvent& slot = events_[static_cast<std::size_t>(numEvents_++)];
    slot = e;
    if (slot.frame >= kBlockFrames)
        slot.frame = kBlockFrames - 1;
    if (isHit(slot.kind) && slot.noteId == kNoNote)
        slot.noteId = newNoteId();
    return true;
}

void NoteRouter::releaseLatch(int track, int frame) noexcept
{
    auto& l = latch_[static_cast<std::size_t>(track)];
    if (l == kNoNote)
        return;
    NoteEvent off {};
    off.track = static_cast<std::uint8_t>(track);
    off.kind = NoteKind::Off;
    off.source = NoteSource::Pad;
    off.frame = static_cast<std::uint8_t>(frame);
    off.noteId = l;
    l = kNoNote;
    push(off);
}

// A live press (velocity > 0) of a resolved track: a TOGGLE track latches its first press and releases on the next.
// Returns whether the note was consumed; heldPads_ / heldMidi_ remember what the release must send.
bool NoteRouter::pushLiveNote(NoteEvent e, int pad) noexcept
{
    const int t = e.track;
    auto& latch = latch_[static_cast<std::size_t>(t)];
    // Note tracks, gated samples and auditions need a slot for the key-up before the attack can sound.
    const auto& settings = settings_[scene_][t];
    if (settings.type == TrackType::Deck)
        return push(e); // a press is all it hears: nothing to hold or to latch
    const bool noteTrack = isNoteTrack(settings.type);
    const bool audition = e.port == LiveNote::kAuditionPort;
    if (pad < 0 && (noteTrack || settings.triggerMode == TriggerMode::Gate || audition))
    {
        const auto slot =
            std::find_if(heldMidi_.begin(), heldMidi_.end(), [](const HeldMidi& h) { return h.noteId == kNoNote; });
        if (slot == heldMidi_.end())
            return false;
        e.noteId = newNoteId();
        // Ordinary sample hits still take their gate from the settings when the block is applied.
        e.gate = e.gate || noteTrack || (audition && settings.triggerMode != TriggerMode::OneShot);
        if (! push(e))
            return false;
        *slot = HeldMidi {e.noteId, e.port, e.channel, e.key, e.track, e.semitones};
        return true;
    }
    if (settings.triggerMode == TriggerMode::Toggle)
    {
        if (pad >= 0)
            heldPads_[static_cast<std::size_t>(pad)] = HeldPad {}; // a TOGGLE lift does nothing
        if (latch != kNoNote)
        {
            releaseLatch(t, 0);
            return true;
        }
        e.noteId = newNoteId();
        latch = e.noteId;
        if (pad >= 0)
            heldPads_[static_cast<std::size_t>(pad)] = HeldPad {static_cast<std::int8_t>(t), e.semitones, e.noteId, 0, true};
        return push(e);
    }
    // A second down on one pitched SCALE pad replaces its previous press. Reserve both events before changing
    // the held slot, so a full live queue can retry the press without losing the original lift.
    if (e.scalePad && pad >= 0)
    {
        const auto& old = heldPads_[static_cast<std::size_t>(pad)];
        if (old.track >= 0 && ! old.toggle)
        {
            if (numEvents_ + 2 > kMaxLiveEvents)
                return false;
            NoteEvent off {};
            off.source = NoteSource::Pad;
            off.kind = NoteKind::Off;
            off.pad = e.pad;
            off.track = static_cast<std::uint8_t>(old.track);
            off.semitones = old.semitones;
            off.noteId = old.noteId;
            push(off);
        }
    }
    e.noteId = newNoteId();
    if (pad >= 0)
        heldPads_[static_cast<std::size_t>(pad)] = HeldPad {static_cast<std::int8_t>(t), e.semitones, e.noteId};
    else
        for (auto& h : heldMidi_)
            if (h.noteId == kNoNote)
            {
                h = HeldMidi {e.noteId, e.port, e.channel, e.key, e.track, e.semitones};
                break;
            }
    return push(e);
}

bool NoteRouter::pushLive(const LiveNote& t) noexcept
{
    if (numEvents_ >= kMaxLiveEvents)
        return false; // not dropped: the engine keeps it queued for the next block
    NoteEvent e {};
    e.frame = 0; // live notes play at the next block's start (one block of latency)
    e.recordFrames = t.recordFrames; // …and are recorded where they were heard
    e.velocity = t.velocity;
    e.kind = t.velocity > 0 ? NoteKind::On : NoteKind::Off;
    e.key = t.key;
    e.channel = t.channel;
    e.port = t.port;
    if (t.deckCueScene >= 0)
    {
        const bool elsewhere = scene_ != t.deckCueScene && t.velocity > 0; // (its lift follows a song that plays on)
        if (elsewhere || t.track >= kTracks || settings_[scene_][t.track].type != TrackType::Deck ||
            ! model::isDeckCueKey(t.key))
            return true; // a queued touch cannot play into a different scene or instrument
        e.source = NoteSource::Midi;
        e.track = t.track;
        e.deck = DeckPad::HotCue;
        e.cueHeld = true;
        if (e.kind == NoteKind::Off)
            e.noteId = newNoteId(); // it ends no note
        return push(e);
    }
    if (t.pad >= 0 && t.pad < base::kPads)
    {
        e.source = NoteSource::Pad;
        const int pad = t.pad;
        e.pad = t.pad;
        auto& held = heldPads_[static_cast<std::size_t>(pad)];
        if (t.pressure)
        {
            const auto pressure = std::min<std::uint8_t>(t.velocity, 127); // lint-ok: MIDI pressure range
            if (held.track < 0 || held.deckCue || held.pressure == pressure)
                return true;
            held.pressure = pressure;
            e.velocity = pressure;
            e.track = static_cast<std::uint8_t>(held.track);
            e.semitones = held.semitones;
            e.noteId = held.noteId;
            e.kind = NoteKind::Pressure;
            e.value = static_cast<float>(pressure) / 127.0f; // lint-ok: normalized MIDI pressure
            return push(e);
        }
        if (t.velocity == 0) // the press's note hears the release, whatever the pad mode is now
        {
            if (held.track < 0)
                return true;
            e.track = static_cast<std::uint8_t>(held.track);
            e.semitones = held.semitones;
            e.noteId = held.noteId;
            if (held.deckCue)
            {
                e.deck = DeckPad::HotCue;
                e.cueHeld = true;
                e.noteId = newNoteId(); // it ends no note
            }
            if (held.toggle)
            {
                e.kind = NoteKind::Pressure;
                e.padReleased = true; // the ribbon needs the physical lift even with zero pressure
            }
            held = HeldPad {};
            return push(e);
        }
        if (suppressPadPresses_)
            return true;
        if (pads_.shift && pads_.mode != PadMode::Mute) // SHIFT + pad: pause that track (A p.89)
        {
            if (pads_.mode == PadMode::Slice && settings_[scene_][pads_.selected].type == TrackType::Deck)
            {
                e.track = pads_.selected;
                e.deck = DeckPad::ClearHotCue;
                return push(e);
            }
            const bool padTrack = pads_.mode == PadMode::Play || pads_.mode == PadMode::Track;
            const int track = padTrack ? pad : pads_.selected;
            latch_[static_cast<std::size_t>(track)] = kNoNote;
            e.track = static_cast<std::uint8_t>(track);
            e.kind = NoteKind::Choke;
            e.velocity = 0;
            return push(e);
        }
        int semis = static_cast<int>(t.key) - 60;
        switch (pads_.mode)
        {
            case PadMode::Play:
            case PadMode::Track:
                e.track = static_cast<std::uint8_t>(pad);
                break;
            case PadMode::Mute: return true;
            case PadMode::Slice: // the pad's slice as a slice-number lock (SlicePadLocks)
                e.track = pads_.selected;
                if (settings_[scene_][pads_.selected].type == TrackType::Deck)
                {
                    if (padsToStep_)
                        return true; // assigning a cue must not start or jump the song
                    e.deck = DeckPad::HotCue;
                    e.cueHeld = true;
                    if (! push(e))
                        return false;
                    held = {.track = static_cast<std::int8_t>(e.track), .deckCue = true};
                    return true;
                }
                if (isNoteTrack(settings_[scene_][pads_.selected].type))
                    return true; // SLICE mode cannot be used on MIDI / AS-1 tracks (the manual): silent
                if (slicePads_ != nullptr)
                {
                    const int slice = slicePads_->slice(e.track, pad);
                    if (slice < 0)
                        return true; // the grid has no slice on this pad: silent
                    e.locks = slicePads_->lock(slice);
                }
                break;
            case PadMode::Scale:
            {
                e.track = pads_.selected;
                const auto& settings = settings_[scene_][pads_.selected];
                if (settings.type == TrackType::Deck)
                {
                    e.deck = DeckPad::Key;
                    e.semitones = clampSemis(semis + scalePadSemitones(settings, pad));
                    return push(e);
                }
                e.scalePad = isNoteTrack(settings.type);
                e.pluginScalePad = settings.type == TrackType::Plugin;
                if (settings.midiScaleType == model::scales::kDrumMap && isNoteTrack(settings.type))
                {
                    const auto drum = settings.drumNotes[static_cast<std::size_t>(pad)];
                    if (drum == model::scales::kDrumOff)
                        return true;
                    semis = scalePadSemitones(settings, pad);
                    e.absoluteNote = static_cast<std::int8_t>(drum);
                }
                else
                    semis += scalePadSemitones(settings, pad);
                break;
            }
        }
        e.semitones = clampSemis(semis);
        e.toStep = padsToStep_ && (pads_.mode == PadMode::Slice || pads_.mode == PadMode::Scale);
        return pushLiveNote(e, pad);
    }
    // Keyboard note (pad −1): MIDI in is relative to NOTE, the touchscreen sends an absolute pitch on note tracks.
    e.source = NoteSource::Midi;
    e.track = static_cast<std::uint8_t>(t.track & (kTracks - 1));
    e.semitones = clampSemis(static_cast<int>(t.key) - 60);
    if (t.velocity > 0)
    {
        if (t.port == LiveNote::kAuditionPort)
        {
            if (t.auditionScene != scene_)
                return true;
            if (isNoteTrack(settings_[scene_][e.track].type))
                e.absoluteNote = static_cast<std::int8_t>(t.key);
            else
            {
                e.semitones = t.auditionSemitones;
                e.gate = t.auditionHeld;
                if (t.auditionSlice >= 0 && slicePads_ != nullptr)
                    e.locks = slicePads_->lock(t.auditionSlice);
            }
        }
        // This block has room. Consume a press refused for lack of a hold slot, or it would
        // block the queued key-ups that free those slots.
        pushLiveNote(e, -1);
        return true;
    }
    for (auto& h : heldMidi_) // note off: the note of the same port / channel / key (a TOGGLE note has none)
        if (h.noteId != kNoNote && h.port == t.port && h.channel == t.channel && h.key == t.key)
        {
            e.track = h.track;
            e.semitones = h.semitones;
            e.noteId = h.noteId;
            pressuredMidi_ &= ~(std::uint64_t {1} << (&h - heldMidi_.data()));
            h = HeldMidi {};
            return push(e);
        }
    return true;
}

std::array<std::uint8_t, kTracks> NoteRouter::padPressure() const noexcept
{
    std::array<std::uint8_t, kTracks> result {};
    for (const auto& held : heldPads_)
        if (held.track >= 0)
        {
            auto& value = result[static_cast<std::size_t>(held.track)];
            if (value < held.pressure)
                value = held.pressure;
        }
    for (auto mask = pressuredMidi_; mask != 0; mask &= mask - 1)
    {
        const auto& held = heldMidi_[static_cast<std::size_t>(__builtin_ctzll(mask))];
        result[held.track] = std::max(result[held.track], held.pressure);
    }
    return result;
}

void NoteRouter::forgetMidiChannel(std::uint8_t port, std::uint8_t channel) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
        if (heldMidi_[i].port == port && heldMidi_[i].channel == channel && heldMidi_[i].releaseVelocity < 0)
        {
            heldMidi_[i] = {};
            pressuredMidi_ &= ~(std::uint64_t {1} << i);
        }
}

void NoteRouter::releaseMidiChannel(int frame, std::uint8_t port, std::uint8_t channel) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
    {
        auto& h = heldMidi_[i];
        if (h.noteId == kNoNote || h.port != port || h.channel != channel ||
            ! isNoteTrack(settings_[scene_][h.track].type))
            continue;
        releaseMidiNote(h, frame, 0);
    }
}

void NoteRouter::midiPressure(std::uint8_t port, std::uint8_t channel, int key, std::uint8_t value) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
    {
        auto& held = heldMidi_[i];
        if (! held.acceptsPressure || held.noteId == kNoNote || held.port != port || held.channel != channel || (key >= 0 && held.key != key))
            continue;
        held.pressure = std::min<std::uint8_t>(value, 127); // lint-ok: MIDI pressure range
        const auto bit = std::uint64_t {1} << i;
        pressuredMidi_ = value > 0 ? pressuredMidi_ | bit : pressuredMidi_ & ~bit;
    }
}

bool NoteRouter::pushMidi(int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                          std::uint8_t velocity, int semitones) noexcept
{
    if (numEvents_ >= kMaxLiveEvents || velocity == 0)
        return false;
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame >= kBlockFrames ? kBlockFrames - 1 : frame));
    e.velocity = velocity;
    e.kind = NoteKind::On;
    e.source = NoteSource::Midi;
    e.key = key;
    e.channel = channel;
    e.port = port;
    e.semitones = clampSemis(semitones);
    if (model::isDeckCueKey(key) && settings_[scene_][e.track].type == TrackType::Deck)
        e.deck = DeckPad::HotCue;
    e.recordFrames = midiRecordFrames_; // recorded where it was heard (setMidiRecordFrames)
    return pushLiveNote(e, -1);
}

// MIDI in on a PLUGIN track's channel: a continuous controller's message (a wheel's CC, bend, pressure) of a track
// that already has one of the same controller, port and channel queued in this block takes its place there, at its own
// frame. The caller keeps the messages whose order counts out of it (MidiStage::pluginInput).
bool NoteRouter::replaceMidi(const NoteEvent& e) noexcept
{
    const bool keyed = e.kind == NoteKind::Cc || e.kind == NoteKind::PolyPressure;
    for (int i = numEvents_ - 1; i >= 0; --i)
    {
        NoteEvent& q = events_[static_cast<std::size_t>(i)];
        if (q.track != e.track || q.kind != e.kind || q.source != NoteSource::Midi || q.port != e.port ||
            q.channel != e.channel || (keyed && q.key != e.key))
            continue;
        q.key = e.key;
        q.velocity = e.velocity;
        q.value = e.value;
        q.frame = e.frame < kBlockFrames ? e.frame : static_cast<std::uint8_t>(kBlockFrames - 1);
        return true;
    }
    return false;
}

void NoteRouter::forgetMidi(int track) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
        if (heldMidi_[i].noteId != kNoNote && heldMidi_[i].track == track)
        {
            heldMidi_[i] = {};
            pressuredMidi_ &= ~(std::uint64_t {1} << i);
        }
}

// The Off of one held MIDI note. A full block keeps the slot and sends the Off in the next block (process()): a gated
// note whose Off was dropped would sound on.
void NoteRouter::releaseMidiNote(HeldMidi& h, int frame, std::uint8_t velocity) noexcept
{
    NoteEvent e {};
    e.track = h.track;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.kind = NoteKind::Off;
    e.source = NoteSource::Midi;
    e.key = h.key;
    // The key-up's release velocity is the plug-in's; the other sinks keep an Off's velocity of 0 (NoteEvent.h).
    e.velocity = settings_[scene_][h.track].type == TrackType::Plugin ? velocity : 0;
    e.channel = h.channel;
    e.port = h.port;
    e.semitones = h.semitones;
    e.noteId = h.noteId;
    e.recordFrames = midiRecordFrames_; // the key-up as heard, as its key was: the recorded length is what was held
    pressuredMidi_ &= ~(std::uint64_t {1} << (&h - heldMidi_.data()));
    if (push(e))
        h = HeldMidi {};
    else
    {
        h.pressure = 0;
        h.acceptsPressure = false;
        h.releaseVelocity = velocity;
        retryMidiOffs_ = true;
    }
}

void NoteRouter::releaseMidi(int track, int port) noexcept
{
    for (auto& h : heldMidi_)
        if (h.track == track && h.noteId != kNoNote && (port < 0 || h.port == port))
            releaseMidiNote(h, 0, 0);
}

void NoteRouter::midiOff(int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                         std::uint8_t velocity) noexcept
{
    // A key still held above the current counter predates the wrap. Rank it before all new positive IDs.
    const auto order = [this](std::int32_t id) noexcept {
        return id > nextId_ ? id - std::numeric_limits<std::int32_t>::max() : id;
    };
    std::array<HeldMidi*, kTracks> oldest {};
    for (auto& h : heldMidi_)
    {
        if (h.noteId == kNoNote || h.releaseVelocity >= 0 || h.port != port || h.channel != channel || h.key != key)
            continue;
        if (settings_[scene_][h.track].type != TrackType::Plugin)
            releaseMidiNote(h, frame, velocity);
        else if (oldest[h.track] == nullptr || order(h.noteId) < order(oldest[h.track]->noteId))
            oldest[h.track] = &h; // overlapping strikes of the same pitch: one key-up per note-on, on each layer
    }
    for (auto* h : oldest)
        if (h != nullptr)
            releaseMidiNote(*h, frame, velocity);
}

void NoteRouter::setChoke(int scene, int track, int group) noexcept
{
    const int s = scene & (kScenes - 1), t = track & (kTracks - 1);
    const auto bit = static_cast<std::uint16_t>(1u << t);
    for (auto& g : groups_[static_cast<std::size_t>(s)])
        g = static_cast<std::uint16_t>(g & ~bit);
    const int gr = group < 0 ? 0 : (group > kChokeGroups ? kChokeGroups : group);
    settings_[s][t].chokeGroup = static_cast<std::uint8_t>(gr);
    if (gr > 0)
        groups_[static_cast<std::size_t>(s)][static_cast<std::size_t>(gr - 1)] |= bit;
}

void NoteRouter::setTrackParam(int scene, int track, TrackField field, float value) noexcept
{
    const int s = scene & (kScenes - 1), t = track & (kTracks - 1);
    TrackSettings& ts = settings_[s][t];
    if (field == TrackField::ChokeGroup)
    {
        setChoke(s, t, static_cast<int>(value + 0.5f));
        return;
    }
    if (! applyTrackParam(ts, field, value))
        return;
    if (field == TrackField::Type)
    {
        auto& mask = midiFxTracks_[s];
        const unsigned bit = 1u << t;
        mask.notes = static_cast<std::uint16_t>(isNoteTrack(ts.type) ? mask.notes | bit : mask.notes & ~bit);
        mask.plugins =
            static_cast<std::uint16_t>(ts.type == TrackType::Plugin ? mask.plugins | bit : mask.plugins & ~bit);
    }
    if (s != scene_)
        return;
    if (field == TrackField::TriggerMode && ts.triggerMode != TriggerMode::Toggle)
        releaseLatch(t, 0);
    if (sinks_ == nullptr)
        return;
    if (field == TrackField::Type)
    {
        latch_[static_cast<std::size_t>(t)] = kNoNote;
        if (preview_.track == t)
            preview({});
        strum_.cancel(t);
        sinks_->setType(t, ts.type);
    }
    else if (field == TrackField::Input)
        sinks_->setInput(t, ts.input);
    else if (field == TrackField::SynthInput)
        sinks_->setSynthInput(t, ts.synthInput);
}

void NoteRouter::setPadMode(PadMode m, bool suppressPresses, bool padsToStep) noexcept
{
    pads_.mode = m;
    suppressPadPresses_ = suppressPresses;
    padsToStep_ = padsToStep;
}

void NoteRouter::setDrumNote(int scene, int track, int pad, std::uint8_t note) noexcept
{
    auto& map = settings_[scene & (kScenes - 1)][track & (kTracks - 1)].drumNotes;
    map[static_cast<std::size_t>(pad & (base::kPads - 1))] = note;
}

void NoteRouter::setScene(int scene) noexcept
{
    if ((scene & (kScenes - 1)) != scene_)
    {
        preview({});
        strum_.reset();
        pressuredMidi_ = 0;
        for (auto& held : heldMidi_)
            held.acceptsPressure = false; // still pair a late note-off with its original press
        for (int t = 0; t < kTracks; ++t)
            releaseLatch(t, 0); // a latch belongs to the scene it was played in
    }
    scene_ = scene & (kScenes - 1);
    if (sinks_ == nullptr)
        return;
    for (int t = 0; t < kTracks; ++t)
    {
        sinks_->setType(t, settings_[scene_][t].type);
        sinks_->setInput(t, settings_[scene_][t].input);
        sinks_->setSynthInput(t, settings_[scene_][t].synthInput);
    }
}

void NoteRouter::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    const int s = scene & (kScenes - 1);
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    if (s == scene_)
    {
        strum_.cancel(a);
        strum_.cancel(b);
    }
    std::swap(settings_[s][a], settings_[s][b]);
    auto& mask = midiFxTracks_[s];
    mask.notes = exchangeBits(mask.notes, a, b);
    mask.plugins = exchangeBits(mask.plugins, a, b);
    for (auto& g : groups_[static_cast<std::size_t>(s)])
        g = exchangeBits(g, a, b);
    if (! live)
        return;
    auto track = [a, b](auto t) noexcept { return static_cast<decltype(t)>(exchangedTrack(t, a, b)); };
    for (auto& h : heldPads_)
        if (h.track >= 0)
            h.track = track(h.track);
    for (auto& h : heldMidi_)
        if (h.noteId != kNoNote)
            h.track = track(h.track);
    for (int k = 0; k < numEvents_; ++k)
        events_[static_cast<std::size_t>(k)].track = track(events_[static_cast<std::size_t>(k)].track);
    for (int k = 0; k < numApplied_; ++k)
        applied_[static_cast<std::size_t>(k)].track = track(applied_[static_cast<std::size_t>(k)].track);
    std::swap(latch_[i], latch_[j]);
    // hits_ stays with the track slot: the panel compares each slot's counter frame to frame (PAD TRIG FLASH), and a
    // swap would read as a trigger on both pads.
    std::swap(chokedAt_[i], chokedAt_[j]);
    std::swap(startedAt_[i], startedAt_[j]);
    std::swap(duckFrame_[i], duckFrame_[j]);
    duckMask_ = exchangeBits(duckMask_, a, b);
    mixerLocked_ = exchangeBits(mixerLocked_, a, b);
}

void NoteRouter::trackSilent(int track) noexcept { latch_[static_cast<std::size_t>(track & (kTracks - 1))] = kNoNote; }

bool NoteRouter::stepAudible(int track, const LockSet* locks) const noexcept
{
    float value = 0;
    const int mute = locks != nullptr && locks->values != nullptr && locks->get(mix::kLockMute, value) ?
                         static_cast<int>(value >= 0.5f) : -1;
    return mixer_ != nullptr ? mixer_->stepAudible(track, mute) : mute != 1;
}

bool NoteRouter::stepsMuted(int t) const noexcept { return mixer_ != nullptr && mixer_->stepsMuted(t); }

bool NoteRouter::muted(int t) const noexcept
{
    return mixer_ != nullptr && (((mixer_->audibleMask() >> t) & 1u) == 0 || mixer_->stepsMuted(t));
}

NoteRouter::LastNote NoteRouter::lastNote(int scene, const NoteEvent& e) const noexcept
{
    const auto& ts = settings(scene, e.track);
    const auto type = ts.type;
    if (type == TrackType::Sample && e.gate && e.locks)
    {
        float ticks = 0.0f;
        if (e.locks->get(static_cast<int>(model::LockSlot::Strum), ticks))
            return {attackDelay(static_cast<int>(std::lround(ticks)), 1, 2, rate_)};
    }
    LastNote last;
    if (! attacks_ || ! isNoteTrack(type))
        return last;
    // The keys as they will sound: `e` is still to go through process.
    const auto semitones = stepSemitones(e, ts, (ownTranspose_ >> (e.track & (kTracks - 1)) & 1u) != 0);
    Attack a;
    if (semitones == e.semitones)
        a = attacks_->attack(e, scene, type, 120.0);
    else
    {
        NoteEvent moved = e;
        moved.semitones = semitones;
        a = attacks_->attack(moved, scene, type, 120.0);
    }
    if (a.strum && std::count(a.keys.begin(), a.keys.end(), -1) < base::kMidiNotesPerStep - 1)
        last.frames = attackDelay(a.strum, 1, 2, rate_);
    if (a.own.delayed)
        for (std::size_t i = 0; i < a.keys.size(); ++i)
            if (float v = 0.0f; a.keys[i] >= 0 && e.locks->get(static_cast<int>(model::kNoteDelaySlots[i]), v))
                last.steps = std::max(last.steps, v);
    return last;
}

// Coalesce rapid encoder edits at the block boundary. The release survives a
// full producer queue. Only the current block borrows the preview lock storage.
void NoteRouter::collectPreview(double bpm) noexcept
{
    const bool due = preview_.gate == Preview::Gate::Timed && previewFrames_ <= kBlockFrames;
    if (previewFrames_ > 0 && (changedPreview_ || due))
    {
        previewOff_.frame = static_cast<std::uint8_t>(changedPreview_ ? 0 : previewFrames_ - 1);
        if (! push(previewOff_))
            return;
        previewFrames_ = 0;
    }
    if (changedPreview_)
    {
        const auto& p = preview_;
        if (! p.count || p.count > p.pitches.size() || p.track >= kTracks || p.scene != scene_ ||
            settings(scene_, p.track).type != p.type || ! model::playsSteps(p.type))
        {
            changedPreview_ = false;
            return;
        }
        previewLocks_ = {};
        previewLocks_.values = previewValues_.data();
        const auto lock = [this](model::LockSlot slot, float v) {
            previewValues_[static_cast<std::size_t>(slot)] = v;
            previewLocks_.set(static_cast<int>(slot));
        };
        for (std::size_t i = 0; i < p.pitches.size(); ++i)
            lock(model::kNoteSlots[i], i < p.count ? static_cast<float>(p.pitches[i] - (i ? p.pitches[0] : 0)) : 0.0f);
        lock(model::LockSlot::Strum, p.strum);
        lock(model::LockSlot::MidiVelocity, p.velocity);
        lock(model::LockSlot::MidiLength, p.length);
        NoteEvent e;
        e.track = p.track;
        e.noteId = newNoteId();
        e.source = NoteSource::Preview;
        e.gate = true;
        e.velocity = p.velocity;
        e.locks = &previewLocks_;
        if (! push(e))
            return;
        changedPreview_ = false;
        previewOff_ = e;
        previewOff_.locks = nullptr;
        previewOff_.velocity = 0;
        previewOff_.kind = NoteKind::Off;
        previewFrames_ = static_cast<int>(rate_ * std::clamp(15.0 * static_cast<double>(p.length) / std::max(1.0, bpm), 0.25, 2.0))
                         + attackDelay(p.strum, 1, p.count > 1 ? 2 : 1, rate_);
    }
    if (previewFrames_ > 0)
        previewFrames_ = std::max(1, previewFrames_ - kBlockFrames); // held past the timer: release at frame zero
}

void NoteRouter::process(TouchArp* arp, double bpm) noexcept
{
    collectPreview(bpm);
    // Stable counting sort by frame into applied_ (≤ 64 events × 64 frames: O(n + 64), no compares).
    bool ordered = true; // the sequencer's steps mostly arrive in frame order: nothing to sort
    for (int i = 1; i < numEvents_; ++i)
        ordered &= events_[static_cast<std::size_t>(i - 1)].frame <= events_[static_cast<std::size_t>(i)].frame;
    if (! ordered)
    {
        std::array<std::uint8_t, kBlockFrames + 1> start {};
        for (int i = 0; i < numEvents_; ++i)
            ++start[static_cast<std::size_t>(events_[static_cast<std::size_t>(i)].frame) + 1];
        for (int f = 1; f <= kBlockFrames; ++f)
            start[static_cast<std::size_t>(f)] = static_cast<std::uint8_t>(start[static_cast<std::size_t>(f)] + start[static_cast<std::size_t>(f - 1)]);
        for (int i = 0; i < numEvents_; ++i)
        {
            const NoteEvent& e = events_[static_cast<std::size_t>(i)];
            applied_[start[e.frame]++] = e;
        }
    }
    else
        std::copy_n(events_.begin(), numEvents_, applied_.begin());

    const auto& groups = groups_[static_cast<std::size_t>(scene_)];
    chokedAt_.fill(-1);
    startedAt_.fill(-1);
    duckMask_ = 0;
    performanceCount_ = 0;
    std::size_t remaining = static_cast<std::size_t>(numEvents_);
    const auto send = [this, &remaining](const NoteEvent& e) noexcept {
        if (! e.chordMember)
            --remaining;
        if (e.chordMember && performanceCount_ >= performance_.size() - remaining)
            return; // reserve room for every original event, particularly releases
        base::copySmall(performance_[performanceCount_++], e);
        if (sinks_ != nullptr && (e.kind != NoteKind::Pressure || e.pad < 0))
            sinks_->push(e);
    };
    for (int i = 0; i < numEvents_; ++i)
    {
        NoteEvent& e = applied_[static_cast<std::size_t>(i)];
        strum_.until(e.frame, send);
        const int t = e.track & (kTracks - 1); // push() refused larger tracks
        const TrackSettings& ts = settings_[scene_][t];
        const bool step = e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger;
        e.ownTranspose = (ownTranspose_ >> t & 1u) != 0;
        const bool audition = e.port == LiveNote::kAuditionPort;
        const bool captured = arp && ! audition && arp->capture(e);
        if (arp && e.kind == NoteKind::On && e.scalePad && t == arp->track() && arp->padScale())
        {
            const int key = arp->padKey(e.pad);
            e.absoluteNote = static_cast<std::int8_t>(key);
            e.semitones = clampSemis(key - ts.midiNote1); // record the pitch heard on this press
        }
        if (captured)
        {
            e.stripKey = true;
            if (liveHits_ && ! e.toStep && e.kind == NoteKind::On)
                liveHits_->onLiveHit(e, e.source == NoteSource::Midi || e.scalePad || pads_.mode == PadMode::Scale);
            if (liveHits_ && e.kind == NoteKind::Off)
                liveHits_->onLiveRelease(e);
            continue;
        }
        // MUTE MODE = STOP STEPS (Mixer::stepsMuted): a muted track's sequencer step does nothing — a lock-only event
        // without locks, so no stage (voice, choke, LFO, MIDI out, ducker) sees a hit; live notes still play.
        if (e.source == NoteSource::Sequencer && isHit(e.kind) && mixer_ != nullptr && mixer_->stepsMuted(t))
        {
            e.stepSuppressed = true;
            e.kind = NoteKind::LockOnly;
            e.locks = nullptr;
        }
        const bool hit = isHit(e.kind);
        if (hit)
        {
            ++hits_[static_cast<std::size_t>(t)]; // the pad-flash feed (wraps)
            if (step)
            {
                e.semitones = stepSemitones(e, ts, e.ownTranspose);
                if (! e.ownTranspose)
                    e.transposed = ts.transpose;
            }
            if (step && ts.type == TrackType::Plugin && e.noteId != kNoNote && e.semitones != 0)
            {
                // Reuse cleared entries before evicting the oldest. A long note can outlive many short ones.
                auto slot = nextStepNote_;
                for (std::size_t probe = 0; probe < stepNotes_.size(); ++probe)
                {
                    const auto candidate = (nextStepNote_ + probe) % stepNotes_.size();
                    if (stepNotes_[candidate].id == kNoNote)
                    {
                        slot = candidate;
                        break;
                    }
                }
                if (stepNotes_[slot].id == kNoNote)
                    ++numStepNotes_;
                stepNotes_[slot] = {e.noteId, e.semitones};
                nextStepNote_ = (slot + 1) % stepNotes_.size();
            }
            if (isLive(e.source))
            {
                bool gate = ts.triggerMode != TriggerMode::OneShot;
                float lockedMode = 0.0f;
                if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kLockSlotTriggerMode, lockedMode))
                    gate = lockedMode >= 0.5f;
                e.gate = e.gate || gate;
            }
        }
        else if (numStepNotes_ != 0 && e.kind == NoteKind::Off && step && e.noteId != kNoNote)
        {
            for (auto& note : stepNotes_)
                if (note.id == e.noteId)
                {
                    e.semitones = note.semitones;
                    note = {};
                    --numStepNotes_;
                    break;
                }
        }
        // TRK-020; a muted track never chokes (A p.23). Once choked in this block, a track needs no second stop
        // until a new On of its own.
        if (e.kind == NoteKind::On && ts.chokeGroup > 0 && sinks_ != nullptr && ! muted(t))
            for (std::uint32_t m = groups[static_cast<std::size_t>(ts.chokeGroup - 1)] & ~(1u << t), u = 0; m != 0;
                 ++u, m >>= 1)
            {
                if (! (m & 1u) || (chokedAt_[u] >= 0 && startedAt_[u] < chokedAt_[u]))
                    continue;
                NoteEvent c {};
                c.track = static_cast<std::uint8_t>(u);
                c.kind = NoteKind::Choke;
                c.source = e.source;
                c.frame = e.frame;
                strum_.cancel(c.track);
                sinks_->push(c);
                latch_[u] = kNoNote;
                chokedAt_[u] = static_cast<std::int8_t>(e.frame);
            }
        if (e.kind == NoteKind::On)
            startedAt_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(e.frame);
        // A held pad's REPEAT note replaces the one its press latched and ends with the pad: the next press plays.
        const bool heldRepeat =
            e.kind == NoteKind::On && e.source == NoteSource::Repeat && e.pad >= 0 && ! isNoteTrack(ts.type);
        if (e.kind == NoteKind::Choke || heldRepeat)
            latch_[static_cast<std::size_t>(t)] = kNoNote;
        if (mixer_ != nullptr && (hit || e.kind == NoteKind::LockOnly))
        {
            // Mixer::applyLocks retargets the strip and re-evaluates the mute/solo gates: only when this note locks a
            // mixer slot or a previous note of the track did (whose Revert this one is), else a no-op.
            const auto bit = 1u << t;
            const bool locks = e.locks != nullptr && e.locks->values != nullptr && (e.locks->mask & kMixerLockSlots) != 0;
            if (locks || (mixerLocked_ & bit) != 0)
            {
                mixer_->applyLocks(t, e.locks, e.frame);
                mixerLocked_ = locks ? (mixerLocked_ | bit) : (mixerLocked_ & ~bit);
            }
        }
        // A step can lock MUTE off for its voice. The track mute still vetoes the sidechain.
        e.ducks = hit && ! muted(t) && (mixer_ == nullptr || ! mixer_->strip(scene_, t).mute);
        if (e.ducks) // the Ducker feed (FX-1240…1242): unmuted On / Half only, the later one in frame order wins
        {
            duckMask_ = static_cast<std::uint16_t>(duckMask_ | 1u << t);
            duckFrame_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(e.frame);
        }
        if (e.kind == NoteKind::AllOff || e.kind == NoteKind::Choke)
            strum_.cancel(t, e.kind == NoteKind::AllOff ? kNoNote : e.noteId);
        if (e.kind == NoteKind::Off && e.noteId != kNoNote)
            strum_.cancel(t, e.noteId);
        if (hit && attacks_ && (isNoteTrack(ts.type) ||
                                (step && ts.type == TrackType::Deck && hasOwnStarts(e.locks))))
        {
            auto output = e;
            strum_.begin(output, attacks_->attack(e, scene_, ts.type, bpm), rate_);
            send(output);
        }
        else
            send(e);
        if (liveHits_ != nullptr && ! audition && ! e.toStep && e.kind == NoteKind::On
            && (e.source == NoteSource::Pad || e.source == NoteSource::Midi || e.source == NoteSource::Repeat))
            liveHits_->onLiveHit(e, e.source == NoteSource::Midi || e.scalePad
                                        || ((e.source == NoteSource::Pad || e.source == NoteSource::Repeat)
                                            && pads_.mode == PadMode::Scale));
        else if (liveHits_ != nullptr && ! audition && e.kind == NoteKind::Off &&
                 (e.source == NoteSource::Midi || e.source == NoteSource::Pad)) // a held key's or pad's length
            liveHits_->onLiveRelease(e);
    }
    strum_.until(kBlockFrames, send);
    strum_.advance(kBlockFrames);
    numApplied_ = numEvents_;
    numEvents_ = 0;
    if (retryMidiOffs_)
    {
        retryMidiOffs_ = false;
        for (auto& h : heldMidi_)
            if (h.releaseVelocity >= 0)
                releaseMidiNote(h, 0, static_cast<std::uint8_t>(h.releaseVelocity));
    }
    if (slicePads_ != nullptr)
        slicePads_->endBlock(); // the next block's pad hits use the other lock bank
}
} // namespace engine::notes
