#include "engine/sources/SourceBank.h"

#include "engine/ExchangeBits.h"
#include "model/InputCodes.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace engine::sources
{
SourceBank::SourceBank() noexcept
{
    split_.fill(-1);
}
SourceBank::~SourceBank() = default;

void SourceBank::prepare(double sampleRate, int maxBlock)
{
    envelopes_.prepare(sampleRate);
    settled_ = false;
    held_ = true;
    numPluginNotes_ = 0;
    nextOwnEnd_ = kWithTrigger;
    pluginNotesOf_.fill(0);
    carry_.fill(false);
    pendingCarry_ = 0;
    split_.fill(-1);
    heldBack_ = {};
    withheld_ = {};
    for (int t = 0; t < kTracks; ++t)
    {
        heldPrints_[idx(t)] = {};
        auto& s = sample_[idx(t)];
        s.attach(&envelopes_, t);
        s.prepare(sampleRate, maxBlock);
        routeThru(t);
        thru_[idx(t)].prepare(sampleRate);
    }
}

void SourceBank::HeldPrint::erase(int i) noexcept
{
    keysHeld -= keys[static_cast<std::size_t>(i)];
    for (int k = i + 1; k < count; ++k)
    {
        notes[static_cast<std::size_t>(k - 1)] = notes[static_cast<std::size_t>(k)];
        plays[static_cast<std::size_t>(k - 1)] = plays[static_cast<std::size_t>(k)];
        keys[static_cast<std::size_t>(k - 1)] = keys[static_cast<std::size_t>(k)];
        starts[static_cast<std::size_t>(k - 1)] = starts[static_cast<std::size_t>(k)];
    }
    --count;
}

const notes::PluginPlay* SourceBank::HeldPrint::observe(const notes::NoteEvent& e, const SourceBank& bank) noexcept
{
    using notes::NoteKind;
    if (e.kind == NoteKind::AllOff || (e.kind == NoteKind::Choke && e.noteId == notes::kNoNote))
        clear();
    else if (e.kind == NoteKind::Off || e.kind == NoteKind::Choke)
    {
        for (int i = count - 1; i >= 0; --i)
            if (notes[static_cast<std::size_t>(i)].noteId == e.noteId)
                erase(i); // every strummed attack of this trigger
    }
    else if ((e.kind == NoteKind::On || e.kind == NoteKind::Half) && ! e.stepSuppressed &&
             e.noteId != notes::kNoNote &&
             (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger))
    {
        // A frozen track plays as a SAMPLE track, so the router left its step's PITCH lock out of the note: a PLUGIN
        // track's step adds it (NoteRouter), and so does the key the thaw will play. The keys are resolved while the
        // trigger's locks are still valid.
        auto step = e;
        float pitch = 0.0f;
        if (printed && e.locks != nullptr && e.locks->values != nullptr && e.locks->get(notes::kLockSlotPitch, pitch))
        {
            const int semitones = e.semitones + static_cast<int>(std::lround(pitch));
            step.semitones = static_cast<std::int8_t>(std::clamp(semitones, -127, 127));
        }
        const auto play = bank.resolvePlugin(step);
        const auto n =
            static_cast<int>(std::count_if(play.keys.begin(), play.keys.end(), [](int k) { return k >= 0; }));
        if (n == 0)
            return nullptr; // nothing in range: playPlugin plays nothing
        // As playPlugin makes room on a live track: its oldest triggers end first.
        while (count > 0 && (keysHeld + n > kPluginNotesPerTrack || count == static_cast<int>(notes.size())))
            erase(0);
        auto& kept = plays[static_cast<std::size_t>(count)];
        kept = play;
        keys[static_cast<std::size_t>(count)] = static_cast<std::uint8_t>(n);
        starts[static_cast<std::size_t>(count)] = bank.frameOf(e.frame);
        keysHeld += n;
        auto& on = notes[static_cast<std::size_t>(count++)];
        on = e;
        on.frame = 0;
        on.locks = nullptr;
        return &kept;
    }
    return nullptr;
}

void SourceBank::freezeState(int scene, int track, bool printed, bool plugin, std::uint64_t pluginKey) noexcept
{
    auto& h = heldPrints_[idx(track)];
    settled_ = false;
    held_ = true;
    // Going on live (UNFREEZE) onto the plug-in the frozen track holds, the notes held for it play on (chaseThaws).
    // Onto another (a live track pasted over the frozen one), none does, as a live track given another plug-in starts
    // it on none (setInstrument).
    const bool thaw = scene == h.scene && plugin && ! printed && (h.printed || h.thawing);
    // Carrying, the plug-in UNFREEZE brought back is the one whatever its key says once it is there: a SAVE or a
    // preset records its state in it (another plug-in comes as another instance: setInstrument). Before, another key
    // is another plug-in (a paste while it loads).
    const bool same = pluginKey == h.pluginKey || (thaw && carrying(track) && instruments_[idx(track)] != nullptr);
    if (scene != h.scene || (! printed && ! plugin) || (thaw && ! same))
        h.clear();
    h.thawing = thaw && same;
    h.printed = printed;
    h.scene = scene;
    h.pluginKey = pluginKey;
    // The print setType carried on: UNFREEZE onto the plug-in it holds goes on to the top (handOver), anything else
    // ends it now.
    const auto bit = static_cast<std::uint16_t>(1u << idx(track));
    if ((pendingCarry_ & bit) != 0)
    {
        pendingCarry_ = static_cast<std::uint16_t>(pendingCarry_ & ~bit);
        if (h.thawing)
            carry_[idx(track)] = true;
        else
            sample_[idx(track)].cancelCarry();
    }
    else if (carrying(track) && ! h.thawing)
        endCarry(track);
}

void SourceBank::endCarry(int track) noexcept
{
    settled_ = false;
    carry_[idx(track)] = false;
    sample_[idx(track)].cancelCarry();
}

void SourceBank::chaseThaws(bool playing) noexcept
{
    for (unsigned m = pendingCarry_; m != 0; m &= m - 1)
    {
        settled_ = false;
        sample_[idx(std::countr_zero(m))].cancelCarry(); // no UNFREEZE came with it (freezeState)
    }
    pendingCarry_ = 0;
    if (! held_) // most blocks: no track has any of it
    {
#if APP_RT_CHECKS
        for (int t = 0; t < kTracks; ++t)
            if (holds(t))
            {
                std::fprintf(stderr, "SourceBank: a track holds notes without held_ being set\n"); // rt-ok: aborts next
                std::abort();
            }
#endif
        return;
    }
    held_ = false;
    for (int t = 0; t < kTracks; ++t)
    {
        auto& h = heldPrints_[idx(t)];
        if (! playing)
        {
            if (carrying(t))
                endCarry(t); // STOP: the print fades as a frozen track's does, and the plug-in is the track's now
            h.clear();
            withheld_[idx(t)].count = 0; // (the chain's notes end with the transport)
        }
        if (h.thawing && ! carrying(t)) // (one carrying its print: at the top, handOver)
            chase(t);
        held_ = held_ || holds(t);
    }
}

bool SourceBank::holds(int track) const noexcept
{
    const auto t = idx(track);
    const auto& h = heldPrints_[t];
    return h.thawing || h.count != 0 || carrying(track) || withheld_[t].count != 0 || split_[t] >= 0 ||
           heldBack_[t].count != 0;
}

void SourceBank::chase(int track) noexcept
{
    const auto t = idx(track);
    auto& h = heldPrints_[t];
    if (! h.thawing || types_[t] != notes::TrackType::Plugin || instruments_[t] == nullptr)
        return;
    // As the track's own triggers, oldest first: each note remembered (playPlugin), so the trigger's Off ends it. On
    // the lane the track has now (exchangeTracks moves the record, not the notes in it), at the handover's frame.
    // Through MIDI FX only a pattern's dry steps reach the plug-in (push): the others are the chain's, which plays
    // nothing held across the thaw, and their Offs go to it. A chain's own notes are never held (deliver).
    if (((divert_ >> t) & 1u) != 0)
    {
        for (int i = 0; i < h.count;)
        {
            if (h.notes[static_cast<std::size_t>(i)].dry)
                ++i;
            else
                h.erase(i);
        }
    }
    for (int i = 0; i < h.count; ++i)
    {
        auto on = h.notes[static_cast<std::size_t>(i)];
        on.track = static_cast<std::uint8_t>(track);
        on.frame = static_cast<std::uint8_t>(split_[t] > 0 ? split_[t] : 0);
        auto play = h.plays[static_cast<std::size_t>(i)]; // a copy: another UNFREEZE counts from the trigger too
        for (std::size_t k = 0; k < play.keys.size(); ++k)
            if (auto& length = play.own.lengths[k]; length != 0)
            {
                // What is left of a note shorter than its trigger; one that is over does not start again.
                const auto left = h.starts[static_cast<std::size_t>(i)] + length - frameOf(on.frame);
                if (left <= 0)
                    play.keys[k] = -1;
                else
                    length = static_cast<std::int32_t>(std::min<std::int64_t>(left, length));
            }
        if (on.transposed != 0 && instruments_[t]->takesTranspose())
            for (int& key : play.keys) // routed while the print played, with the TRANSPOSE this plug-in adds itself
                if (key >= 0)
                    key = std::clamp(key - on.transposed, 0, 127); // lint-ok: MIDI key range
        playPlugin(on, *instruments_[t], &play);
    }
    h.thawing = false;
}

namespace
{
// The context a carrying track's plug-in plays in: the transport stopped where this block starts.
BlockContext stoppedAt(const BlockContext& ctx) noexcept
{
    auto c = ctx;
    c.playing = c.startedThisBlock = c.stoppedThisBlock = c.hardStopThisBlock = c.locatedThisBlock = false;
    c.ppqEnd = c.ppqStart;
    return c;
}

// The context of a plug-in whose track STOP STEPS mutes: the transport stopped, but a STOP still ends its notes.
BlockContext stepsMutedAt(const BlockContext& ctx) noexcept
{
    auto c = stoppedAt(ctx);
    c.stoppedThisBlock = ctx.stoppedThisBlock;
    c.hardStopThisBlock = ctx.hardStopThisBlock;
    return c;
}
} // namespace

void SourceBank::handOver(int frame, double ppq, bool wrap, bool midPass, const BlockContext& ctx) noexcept
{
    if (! held_)
        return;
    settled_ = false;
    for (int t = 0; t < kTracks; ++t)
    {
        auto& q = heldBack_[idx(t)];
        if (split_[idx(t)] < 0 && q.count == 0)
            continue;
        // A handover the block did not render (render() ends it): its notes go now, at the block's start.
        split_[idx(t)] = -1;
        for (int i = 0; i < q.count; ++i)
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
                inst->push(q.events[static_cast<std::size_t>(i)]);
        q.count = q.chased = 0;
    }
    for (int t = 0; t < kTracks; ++t)
    {
        if (! carrying(t))
            continue;
        auto& sample = sample_[idx(t)];
        const bool ready = instruments_[idx(t)] != nullptr;
        if (ctx.locatedThisBlock)
        {
            // A locate: the print would not follow it. The plug-in from the block's start (when it is there yet: else
            // chaseThaws plays the held notes onto it as it comes, as for a stopped transport's UNFREEZE).
            sample.endCarry(0);
            if (ready)
            {
                split_[idx(t)] = 0;
                splitPpq_[idx(t)] = ctx.ppqStart;
            }
            else
                carry_[idx(t)] = false;
            continue;
        }
        if (frame < 0)
            continue;
        if (midPass || (! wrap && ! ready))
        {
            sample.endCarry(frame); // a switch: the old pattern's print ends (the plug-in waits for a pass's start)
            continue;
        }
        if (! ready)
        {
            sample.restartCarry(frame, ctx.bpm); // the plug-in still loads: the print goes round once more
            continue;
        }
        split_[idx(t)] = frame; // (the print ends there as the notes up to it have gated it: handOverNow)
        splitPpq_[idx(t)] = ppq;
    }
}

void SourceBank::handOverNow(int track) noexcept
{
    settled_ = false;
    carry_[idx(track)] = false;
    sample_[idx(track)].endCarry(split_[idx(track)]); // (none: a switch ended it)
    chase(track); // before the top's own notes: as the live track, the held notes started before them
    heldBack_[idx(track)].chased = heldBack_[idx(track)].count;
}

std::int64_t SourceBank::frameOf(int frame) const noexcept
{
    return ctx_ != nullptr ? static_cast<std::int64_t>(ctx_->blockIndex) * kBlockFrames + frame : frame;
}

void SourceBank::endOwnNotes() noexcept
{
    const auto start = frameOf(0);
    if (nextOwnEnd_ >= start + kBlockFrames)
        return;
    nextOwnEnd_ = kWithTrigger;
    for (int i = 0; i < numPluginNotes_;)
    {
        const PluginNote n = pluginNotes_[static_cast<std::size_t>(i)];
        if (n.endsAt >= start + kBlockFrames)
        {
            nextOwnEnd_ = std::min(nextOwnEnd_, n.endsAt);
            ++i;
            continue;
        }
        pluginNotes_[static_cast<std::size_t>(i)] = pluginNotes_[static_cast<std::size_t>(--numPluginNotes_)];
        --pluginNotesOf_[idx(n.track)];
        auto* inst = instruments_[idx(n.track)];
        if (inst == nullptr)
            continue;
        notes::NoteEvent off {};
        off.kind = notes::NoteKind::Off;
        off.frame = static_cast<std::uint8_t>(std::max<std::int64_t>(n.endsAt - start, 0));
        off.track = n.track;
        off.source = n.source;
        off.channel = n.channel;
        off.noteId = n.id;
        off.semitones = n.semitones;
        toInstrument(n.track, *inst, off);
    }
}

void SourceBank::finishHandovers() noexcept
{
    for (int t = 0; t < kTracks; ++t)
        if (carrying(t) && split_[idx(t)] >= 0)
            handOverNow(t);
}

void SourceBank::push(const notes::NoteEvent& e) noexcept
{
    using notes::NoteKind;
    using notes::NoteSource;
    // A carried print is gated as a frozen track's (SampleInstrument::push), up to the top: its steps (STOP STEPS), a
    // choke. The top's own are the plug-in's: the print fades out there as it was (handOverNow).
    settled_ = false;
    const int split = split_[idx(e.track)];
    if (auto& sample = sample_[idx(e.track)];
        sample.carrying() && (split < 0 || e.frame < split) &&
        (e.kind == NoteKind::Choke ||
         ((e.kind == NoteKind::On || e.kind == NoteKind::Half || e.kind == NoteKind::LockOnly) &&
          (e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger))))
        sample.push(e);
    const bool note = e.kind == NoteKind::On || e.kind == NoteKind::Half || e.kind == NoteKind::Off;
    if (note && ! e.dry && ((divert_ >> e.track) & 1u) != 0)
        return; // the MIDI FX stage plays it (Engine::stepMidiFx)
    deliver(e, true);
}

void SourceBank::deliver(const notes::NoteEvent& e, bool resolve) noexcept
{
    settled_ = false;
    const int t = e.track;
    auto& h = heldPrints_[idx(t)];
    const int split = split_[idx(t)];
    if (split >= 0 && e.frame >= split && carrying(t))
        handOverNow(t); // the top: the notes held for it (this block's before the top too) go on first
    // The track's own notes, not a MIDI FX chain's (pushGenerated).
    const auto* play = resolve && (h.printed || types_[idx(t)] == notes::TrackType::Plugin)
                           ? h.observe(e, *this)
                           : nullptr;
    held_ = held_ || h.count != 0;
    using notes::NoteKind;
    using notes::NoteSource;
    if (types_[idx(t)] == notes::TrackType::Plugin && (carrying(t) || e.frame < split) &&
        (e.kind == NoteKind::On || e.kind == NoteKind::Half || e.kind == NoteKind::Off) &&
        (e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger))
    {
        // Before the top the print plays the steps (a chain's from them too): the plug-in, live notes only. A chain's
        // note kept from it is not ended on it either, as its Off comes (a length's or a flush's, sourced as a pad's).
        if (! resolve && e.noteId != notes::kNoNote)
        {
            if (e.kind == NoteKind::Off)
                (void) withheld(t, e.noteId); // (ended before the top: forgotten)
            else
                withhold(t, e.noteId);
        }
        return;
    }
    if (! resolve && (e.kind == NoteKind::Off || e.kind == NoteKind::Choke) && e.noteId != notes::kNoNote &&
        withheld(t, e.noteId))
        return;
    switch (types_[idx(t)])
    {
        case notes::TrackType::Sample:
            if (e.kind == notes::NoteKind::On && pluginPlay_ && e.source != notes::NoteSource::Midi && ! e.loopRestart &&
                pluginPlay_->playsSampleChord(e))
            {
                auto root = e;
                root.semitones = 0;
                const auto chord = resolvePlugin(root);
                sample_[idx(t)].pushChord(e, &chord);
                return;
            }
            sample_[idx(t)].push(e);
            return;
        case notes::TrackType::Thru: return; // no notes: the input plays
        case notes::TrackType::Deck: // the pad starts and pauses the song
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
                inst->push(e);
            return;
        case notes::TrackType::Midi:
        case notes::TrackType::As1:
        case notes::TrackType::Plugin:
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
            {
                if (resolve && types_[idx(t)] == notes::TrackType::Plugin)
                    playPlugin(e, *inst, play);
                else
                    toInstrument(t, *inst, e);
                return;
            }
            if (auto* sink = noteSinks_[idx(t)]; sink != nullptr)
                sink->push(e);
            return;
    }
}

notes::PluginPlay SourceBank::resolvePlugin(const notes::NoteEvent& e) const noexcept
{
    if (pluginPlay_ != nullptr)
        return pluginPlay_->pluginPlay(e);
    notes::PluginPlay play;
    play.keys[0] = std::clamp(60 + e.semitones, 0, 127);
    play.velocity = e.velocity;
    return play;
}

// A PLUGIN track's full and half triggers play the track's notes (PluginPlaySource): NOTE with the event's
// own noteId, NOTE2–8 with ids of their own, each remembered with its pitch. A note shorter than its trigger ends by
// itself (endOwnNotes). The trigger's Off (or the choke of that one note) then ends every other note it started, each
// on the key it sounds: the Off itself names only the trigger. A track-wide AllOff / Choke forgets the track's notes.
// The other kinds pass as they are.
void SourceBank::playPlugin(const notes::NoteEvent& e, InstrumentSource& inst, const notes::PluginPlay* resolved) noexcept
{
    using notes::NoteKind;
    const bool one = e.noteId != notes::kNoNote;
    if ((e.kind == NoteKind::On || e.kind == NoteKind::Half) && one)
    {
        const auto play = resolved ? *resolved : resolvePlugin(e);
        const auto count =
            static_cast<int>(std::count_if(play.keys.begin(), play.keys.end(), [](int k) { return k >= 0; }));
        if (count == 0)
            return; // nothing in range
        // No room on the track: its oldest trigger ends first (one that nothing else would end, or a very long note).
        auto& held = pluginNotesOf_[idx(e.track)];
        while (held + count > kPluginNotesPerTrack)
        {
            const PluginNote* oldest = nullptr;
            for (int i = 0; i < numPluginNotes_; ++i)
                if (const auto& n = pluginNotes_[static_cast<std::size_t>(i)];
                    n.track == e.track && (oldest == nullptr || static_cast<std::int32_t>(n.order - oldest->order) < 0))
                    oldest = &n;
            if (oldest == nullptr)
                break;
            notes::NoteEvent off = e;
            off.kind = NoteKind::Off;
            off.velocity = 0;
            endPluginNotes(e.track, oldest->owner, off, inst);
        }
        const auto order = pluginOrder_++;
        bool first = ! e.chordMember;
        for (std::size_t k = 0; k < play.keys.size(); ++k)
        {
            if (play.keys[k] < 0)
                continue;
            notes::NoteEvent on = e;
            on.kind = NoteKind::On;
            on.semitones = static_cast<std::int8_t>(play.keys[k] - 60);
            on.velocity = static_cast<std::uint8_t>(
                std::clamp(play.own.velocity(k, play.velocity), 1, 127)); // lint-ok: MIDI velocity range
            if (! first)
                on.noteId = static_cast<std::int32_t>(0x60000000u | (pluginNoteSeq_++ & 0x1FFFFFFFu));
            first = false;
            auto& note = pluginNotes_[static_cast<std::size_t>(numPluginNotes_++)];
            note = {kWithTrigger, e.noteId, on.noteId, order, on.semitones, e.track, e.channel, e.source};
            if (const auto length = play.own.lengths[k]; length != 0 && (e.gateFrames <= 0 || length < e.gateFrames))
            {
                note.endsAt = frameOf(e.frame) + length;
                nextOwnEnd_ = std::min(nextOwnEnd_, note.endsAt);
            }
            ++held;
            toInstrument(e.track, inst, on);
        }
        return;
    }
    if ((e.kind == NoteKind::Off || e.kind == NoteKind::Choke) && one)
    {
        // Drop the lift of a note already ended or one from before the track hosted this plug-in.
        endPluginNotes(e.track, e.noteId, e, inst);
        return;
    }
    if (e.kind == NoteKind::AllOff || e.kind == NoteKind::Choke)
        forgetPluginNotes(e.track);
    toInstrument(e.track, inst, e);
}

void SourceBank::toInstrument(int track, InstrumentSource& inst, const notes::NoteEvent& e) noexcept
{
    const auto t = idx(track);
    const int split = split_[t];
    if (split < 0 || e.frame < split)
    {
        inst.push(e);
        return;
    }
    // From the top on: the call that starts there (renderHandover), at its frame 0.
    using notes::NoteKind;
    auto& q = heldBack_[t];
    const auto drop = [&q](int i)
    {
        std::move(q.events.begin() + i + 1, q.events.begin() + q.count, q.events.begin() + i);
        --q.count;
        if (i < q.chased)
            --q.chased;
    };
    const bool ends = e.kind == NoteKind::Off || e.kind == NoteKind::Choke || e.kind == NoteKind::AllOff;
    if (ends && e.frame == split)
    {
        // A held note ending on the top: the plug-in does not start it there (a choke without a note, ALL OFF: none
        // of them; the end still goes, for the notes played live).
        const bool all = e.kind == NoteKind::AllOff || e.noteId == notes::kNoNote;
        for (int i = q.chased - 1; i >= 0; --i)
            if (const auto& c = q.events[static_cast<std::size_t>(i)];
                c.kind == NoteKind::On && (all || c.noteId == e.noteId))
            {
                drop(i);
                if (! all)
                    return;
            }
    }
    if (q.count == static_cast<int>(q.events.size()))
    {
        // Full (a flood of notes and controller messages): an end takes the latest start's place, so no note sticks.
        int i = q.count - 1;
        while (ends && i >= 0 && q.events[static_cast<std::size_t>(i)].kind != NoteKind::On &&
               q.events[static_cast<std::size_t>(i)].kind != NoteKind::Half)
            --i;
        if (! ends || i < 0)
            return;
        drop(i);
    }
    auto& held = q.events[static_cast<std::size_t>(q.count++)];
    held = e;
    held.frame = static_cast<std::uint8_t>(e.frame - split);
}

void SourceBank::withhold(int track, std::int32_t id) noexcept
{
    held_ = true;
    auto& w = withheld_[idx(track)];
    if (w.count < static_cast<int>(w.ids.size()))
        w.ids[static_cast<std::size_t>(w.count++)] = id;
    else
    {
        w.ids[static_cast<std::size_t>(w.next)] = id; // the oldest, about: its Off comes, if ever, to the plug-in
        w.next = (w.next + 1) % static_cast<int>(w.ids.size());
    }
}

bool SourceBank::withheld(int track, std::int32_t id) noexcept
{
    auto& w = withheld_[idx(track)];
    for (int i = 0; i < w.count; ++i)
        if (w.ids[static_cast<std::size_t>(i)] == id)
        {
            w.ids[static_cast<std::size_t>(i)] = w.ids[static_cast<std::size_t>(--w.count)];
            return true;
        }
    return false;
}

bool SourceBank::endPluginNotes(int track, std::int32_t owner, notes::NoteEvent end, InstrumentSource& inst) noexcept
{
    bool found = false;
    for (int i = 0; i < numPluginNotes_;)
    {
        const PluginNote n = pluginNotes_[static_cast<std::size_t>(i)];
        if (n.track != track || (owner != notes::kNoNote && n.owner != owner))
        {
            ++i;
            continue;
        }
        pluginNotes_[static_cast<std::size_t>(i)] = pluginNotes_[static_cast<std::size_t>(--numPluginNotes_)];
        --pluginNotesOf_[idx(track)];
        end.track = n.track;
        end.source = n.source;
        end.channel = n.channel;
        end.noteId = n.id;
        end.semitones = n.semitones;
        toInstrument(track, inst, end);
        found = true;
    }
    return found;
}

void SourceBank::forgetPluginNotes(int track) noexcept
{
    for (int i = 0; i < numPluginNotes_;)
        if (pluginNotes_[static_cast<std::size_t>(i)].track == track)
            pluginNotes_[static_cast<std::size_t>(i)] = pluginNotes_[static_cast<std::size_t>(--numPluginNotes_)];
        else
            ++i;
    pluginNotesOf_[idx(track)] = 0;
}

void SourceBank::setNoteDivert(std::uint16_t tracks) noexcept
{
    for (unsigned added = tracks & ~static_cast<unsigned>(divert_); added != 0; added &= added - 1)
    {
        const int t = std::countr_zero(added);
        if (auto* inst = instruments_[idx(t)]; inst != nullptr && pluginNotesOf_[idx(t)] > 0)
        {
            notes::NoteEvent off {};
            off.kind = notes::NoteKind::Off;
            endPluginNotes(t, notes::kNoNote, off, *inst);
        }
        forgetPluginNotes(t);
        if (auto& h = heldPrints_[idx(t)]; ! h.thawing)
            h.clear(); // ended: nothing for UNFREEZE to play on (a thawing track joins its chain now: chaseThaws)
    }
    divert_ = tracks;
}

void SourceBank::setType(int track, notes::TrackType type) noexcept
{
    auto& current = types_[idx(track)];
    if (type == current)
        return;
    settled_ = false;
    const auto bit = static_cast<std::uint16_t>(1u << idx(track));
    if (carrying(track) || (pendingCarry_ & bit) != 0)
    {
        pendingCarry_ = static_cast<std::uint16_t>(pendingCarry_ & ~bit);
        endCarry(track); // the track is another type now
    }
    if (current == notes::TrackType::Sample)
    {
        // A printed track going live while the transport plays: its print plays on, if this is UNFREEZE (freezeState).
        if (type == notes::TrackType::Plugin && ctx_ != nullptr && ctx_->playing && sample_[idx(track)].beginCarry())
            pendingCarry_ = static_cast<std::uint16_t>(pendingCarry_ | bit);
        else
            sample_[idx(track)].stop();
    }
    else if (current == notes::TrackType::Plugin && instruments_[idx(track)] != nullptr)
    {
        instruments_[idx(track)]->allNotesOff(0); // its release tail still renders (render: sounding)
        forgetPluginNotes(track);
    }
    else if (current == notes::TrackType::Deck && instruments_[idx(track)] != nullptr)
        instruments_[idx(track)]->allNotesOff(0); // the song fades out and pauses
    else if (notes::isNoteTrack(current))
        if (auto* sink = noteSinks_[idx(track)]; sink != nullptr)
            sink->allNotesOff(0);
    current = type;
    routeThru(track);
}

void SourceBank::setInput(int track, int inputCode) noexcept
{
    thruCode_[idx(track)] = static_cast<std::uint8_t>(model::input::clampCode(inputCode));
    routeThru(track);
}

void SourceBank::setSynthInput(int track, int mode) noexcept
{
    synthInput_[idx(track)] = static_cast<std::uint8_t>(model::input::synthInputCode(mode) < 0 ? 0 : mode);
    routeThru(track);
}

void SourceBank::routeThru(int track) noexcept
{
    settled_ = false;
    const auto t = idx(track);
    auto& thru = thru_[t];
    const bool midiOnly = types_[t] == notes::TrackType::Midi ||
                          (types_[t] == notes::TrackType::As1 && synthInput_[t] == model::input::kSynthInputOff);
    midiOnly_ = static_cast<std::uint16_t>(midiOnly ? midiOnly_ | (1u << t) : midiOnly_ & ~(1u << t));
    if (types_[t] == notes::TrackType::Thru)
    {
        thru.setInput(thruCode_[t]);
        thru.setActive(true);
        return;
    }
    const int code = model::input::synthInputCode(synthInput_[t]);
    if (types_[t] == notes::TrackType::As1 && code >= 0)
    {
        thru.setInput(code);
        thru.setActive(true);
        return;
    }
    thru.setActive(false); // fades out on the input it was playing (the code it last played stays)
}

void SourceBank::setMode2000(bool on) noexcept
{
    settled_ = false;
    const auto kind = on ? voice::InterpolatorKind::Linear : voice::InterpolatorKind::Hermite4;
    for (auto& s : sample_)
        s.voice().setQuality(kind);
    envelopes_.setMode2000(on); // the SAMPLE tracks' notes from the next one on (AmpEnvelopeBank.h)
}

void SourceBank::setStockPlayback(bool on) noexcept
{
    settled_ = false;
    for (auto& s : sample_)
        s.voice().setStockPlayback(on);
    envelopes_.setStockPlayback(on);
}

void SourceBank::setInstrument(int track, InstrumentSource* inst, bool fade, bool heard) noexcept
{
    auto& cur = instruments_[idx(track)];
    if (fade && ! heard) // the scenes before the one being left too: the mute held their tails back
        for (auto& f : fading_[idx(track)])
            f.heard = false;
    if (cur == inst)
        return;
    settled_ = false;
    if (cur != nullptr && carrying(track))
    {
        // The plug-in UNFREEZE brought back is replaced (a paste) or gone: the carry ends, with the notes held for it.
        endCarry(track);
        heldPrints_[idx(track)].clear();
        heldPrints_[idx(track)].thawing = false;
    }
    forget(inst); // an instrument coming back while it fades takes over from where it is
    forgetPluginNotes(track); // the one leaving ends its notes itself (allNotesOff, or it is dropped)
    if (cur != nullptr && fade)
    {
        if (heard)
            cur->allNotesOff(0);
        auto& f = fading_[idx(track)];
        if (auto* oldest = f[kFading - 1].source; oldest != nullptr && ctx_ != nullptr)
            oldest->drop(*ctx_);              // it is never rendered again: it lets go now, not when it is torn down
        for (int i = kFading - 1; i > 0; --i) // the oldest fade is dropped
            f[static_cast<std::size_t>(i)] = f[static_cast<std::size_t>(i - 1)];
        f[0] = {cur, ctx_ != nullptr ? ctx_->ppqStart : 0.0, heard};
    }
    cur = inst;
}

void SourceBank::exchangeTracks(int a, int b) noexcept
{
    const auto i = idx(a), j = idx(b);
    if (i == j)
        return;
    settled_ = false;
    sample_[i].exchange(sample_[j]);
    envelopes_.exchangeLanes(static_cast<int>(i), static_cast<int>(j));
    std::swap(thru_[i], thru_[j]);
    std::swap(thruCode_[i], thruCode_[j]);
    std::swap(synthInput_[i], synthInput_[j]);
    std::swap(types_[i], types_[j]);
    midiOnly_ = exchangeBits(midiOnly_, static_cast<int>(i), static_cast<int>(j));
    std::swap(instruments_[i], instruments_[j]);
    std::swap(fading_[i], fading_[j]);
    std::swap(heldPrints_[i], heldPrints_[j]);
    std::swap(carry_[i], carry_[j]);
    pendingCarry_ = exchangeBits(pendingCarry_, static_cast<int>(i), static_cast<int>(j));
    std::swap(split_[i], split_[j]);
    std::swap(splitPpq_[i], splitPpq_[j]);
    std::swap(heldBack_[i], heldBack_[j]);
    std::swap(withheld_[i], withheld_[j]);
    for (int k = 0; k < numPluginNotes_; ++k) // a sounding note stays with its instrument
        if (auto& n = pluginNotes_[static_cast<std::size_t>(k)]; n.track == i)
            n.track = static_cast<std::uint8_t>(j);
        else if (n.track == j)
            n.track = static_cast<std::uint8_t>(i);
    std::swap(pluginNotesOf_[i], pluginNotesOf_[j]);
}

std::uint16_t SourceBank::ownTranspose() const noexcept
{
    unsigned tracks = 0;
    for (std::size_t t = 0; t < instruments_.size(); ++t)
        if (types_[t] == notes::TrackType::Plugin && instruments_[t] != nullptr && instruments_[t]->takesTranspose())
            tracks |= 1u << t;
    return static_cast<std::uint16_t>(tracks);
}

void SourceBank::forget(const InstrumentSource* inst) noexcept
{
    if (inst == nullptr)
        return;
    for (auto& f : fading_)
        for (auto& p : f)
            if (p.source == inst)
                p = {};
}

int SourceBank::fadingInstruments(int track) const noexcept
{
    int n = 0;
    for (const auto& p : fading_[idx(track)])
        n += p.source != nullptr ? 1 : 0;
    return n;
}

bool SourceBank::renderIdle() noexcept
{
#if APP_RT_CHECKS
    if (settled_ && ! tracksIdle())
    {
        std::fprintf(stderr, "SourceBank: a track woke without settled_ being cleared\n"); // rt-ok: aborts next
        std::abort();
    }
#endif
    settled_ = settled_ || tracksIdle();
    return settled_;
}

bool SourceBank::tracksIdle() const noexcept
{
    for (std::size_t i = 0; i < sample_.size(); ++i)
    {
        if (! sample_[i].renderIdle() || thru_[i].active() || thru_[i].sounding() || instruments_[i] != nullptr)
            return false;
        for (const auto& f : fading_[i])
            if (f.source != nullptr)
                return false;
    }
    return true;
}

bool SourceBank::sounding(int track) const noexcept
{
    const auto t = idx(track);
    if (sample_[t].sounding() || thru_[t].sounding())
        return true;
    if (instruments_[t] != nullptr && instruments_[t]->sounding())
        return true;
    return fadingInstruments(track) > 0;
}

namespace
{
// Renders `inst` and writes (wrote = false) or adds its block into l/r. True = something was written.
bool renderInstrument(InstrumentSource& inst, const BlockContext& ctx, float* l, float* r, bool wrote,
                      LineInput input = {}) noexcept
{
    if (! wrote)
        return inst.renderWithInput(ctx, input, l, r);
    alignas(16) float il[kBlockFrames];
    alignas(16) float ir[kBlockFrames];
    if (! inst.renderWithInput(ctx, input, il, ir))
        return false;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] += il[i];
        r[i] += ir[i];
    }
    return true;
}
} // namespace

// The block of the handover: up to the top as if stopped, from it playing, the transport starting on its first frame
// (its PPQ the top's), with the notes held back for it.
bool SourceBank::renderHandover(int track, InstrumentSource& inst, const BlockContext& ctx, float* l, float* r,
                                bool wrote, LineInput input) noexcept
{
    const auto t = idx(track);
    const int f = split_[t];
    split_[t] = -1; // its notes go straight to it again
    carry_[t] = false;
    alignas(16) float hl[kBlockFrames] {};
    alignas(16) float hr[kBlockFrames] {};
    bool any = false;
    if (f > 0)
    {
        auto before = stoppedAt(ctx);
        before.frames = f;
        LineInput unheard; // as while the print carries on
        unheard.tracks = {input.tracks.feed, input.tracks.own, false};
        any = inst.renderWithInput(before, unheard, hl, hr);
    }
    auto& q = heldBack_[t];
    for (int i = 0; i < q.count; ++i)
        inst.push(q.events[static_cast<std::size_t>(i)]);
    q.count = q.chased = 0;
    auto from = ctx;
    from.offset = f;
    from.frames = kBlockFrames - f;
    from.ppqStart = splitPpq_[t];
    from.startedThisBlock = true;
    if ((stepsMuted_ >> t & 1u) != 0)
        from = stepsMutedAt(from);
    alignas(16) float fl[kBlockFrames];
    alignas(16) float fr[kBlockFrames];
    if (input.left)
        input.left += f;
    if (input.right)
        input.right += f;
    const bool sounds = inst.renderWithInput(from, input, fl, fr);
    if (! any && ! sounds)
        return false;
    for (int i = f; i < kBlockFrames; ++i)
    {
        hl[i] = sounds ? fl[i - f] : 0.0f;
        hr[i] = sounds ? fr[i - f] : 0.0f;
    }
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] = wrote ? l[i] + hl[i] : hl[i];
        r[i] = wrote ? r[i] + hr[i] : hr[i];
    }
    return true;
}

bool SourceBank::render(int track, const float* const* in, int numIn, float* l, float* r,
                        voice::LayerRead* layer) noexcept
{
    const auto t = idx(track);
    bool wrote = sample_[t].render(l, r, layer); // a SAMPLE note keeps fading after a type change
    if (thru_[t].render(in, numIn, l, r, wrote))
        wrote = true;
    static const BlockContext kIdle {};
    const BlockContext& ctx = ctx_ != nullptr ? *ctx_ : kIdle;
    if (auto* inst = instruments_[t];
        inst != nullptr && (types_[t] == notes::TrackType::Plugin || types_[t] == notes::TrackType::Deck ||
                            inst->sounding()))
    {
        // Never keep an outgoing scene, a replaced track or a frozen tail alive with fresh input.
        LineInput input;
        if (types_[t] == notes::TrackType::Plugin && in && (! carrying(track) || split_[t] >= 0))
        {
            if (numIn > model::input::kInLineL)
                input.left = in[model::input::kInLineL];
            if (numIn > model::input::kInLineR)
                input.right = in[model::input::kInLineR];
        }
        // A carried track asks already, to have the tracks it wants from the handover's first frame on.
        if (types_[t] == notes::TrackType::Plugin)
            input.tracks = {feed_, track + 1, ! carrying(track) || split_[t] >= 0};
        const bool stepsMuted = (stepsMuted_ >> t & 1u) != 0 && types_[t] == notes::TrackType::Plugin;
        if (split_[t] >= 0)
            wrote = renderHandover(track, *inst, ctx, l, r, wrote, input) || wrote;
        else
            wrote = renderInstrument(*inst, carrying(track) ? stoppedAt(ctx) : stepsMuted ? stepsMutedAt(ctx) : ctx, l,
                                     r, wrote, input) || wrote;
    }
    for (auto& f : fading_[t])
    {
        if (f.source == nullptr)
            continue;
        // Let the old scene's voices ring, with its sequencer stopped at the handoff.
        auto tail = ctx;
        tail.playing = tail.startedThisBlock = tail.stoppedThisBlock = false;
        tail.ppqStart = tail.ppqEnd = f.stopPpq;
        if (! f.heard)
        {
            f.source->drop(tail);
            f = {};
            continue;
        }
        wrote = renderInstrument(*f.source, tail, l, r, wrote) || wrote;
        if (! f.source->sounding())
            f = {};
    }
    return wrote;
}
} // namespace engine::sources
