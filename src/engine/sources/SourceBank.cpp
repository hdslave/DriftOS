#include "engine/sources/SourceBank.h"

#include <utility>

namespace engine::sources
{
SourceBank::SourceBank() noexcept = default;
SourceBank::~SourceBank() = default;

void SourceBank::prepare(double sampleRate, int maxBlock)
{
    envelopes_.prepare(sampleRate);
    for (int t = 0; t < kTracks; ++t)
    {
        heldPrints_[idx(t)] = {};
        auto& s = sample_[idx(t)];
        s.attach(&envelopes_, t);
        s.prepare(sampleRate, maxBlock);
        thru_[idx(t)].setActive(types_[idx(t)] == notes::TrackType::Thru);
        thru_[idx(t)].prepare(sampleRate);
    }
}

void SourceBank::HeldPrint::observe(const notes::NoteEvent& e) noexcept
{
    using notes::NoteKind;
    if (e.kind == NoteKind::AllOff || (e.kind == NoteKind::Choke && e.noteId == notes::kNoNote))
        count = 0;
    else if (e.kind == NoteKind::Off || e.kind == NoteKind::Choke)
    {
        for (int i = 0; i < count; ++i)
            if (notes[i].noteId == e.noteId)
            {
                notes[i] = notes[--count];
                break;
            }
    }
    else if (e.kind == NoteKind::On && e.noteId != notes::kNoNote &&
             (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger) &&
             count < static_cast<int>(notes.size()))
    {
        auto& on = notes[count++];
        on = e;
        on.frame = 0;
        on.locks = nullptr;
    }
}

void SourceBank::freezeState(int scene, int track, bool printed, bool plugin) noexcept
{
    auto& h = heldPrints_[idx(track)];
    if (scene != h.scene || (! printed && ! plugin))
        h.count = 0;
    h.thawing = scene == h.scene && plugin && ! printed && (h.printed || h.thawing);
    // Frozen in its scene (a frozen track runs as a SAMPLE track): the print's mix holds what the live instrument was
    // sounding. A switch to the scene, or a thaw, is no landing.
    auto& notes = sample_[idx(track)].frozenNotes();
    if (scene != h.scene || ! printed)
        notes.land(false);
    else if (! h.printed)
        notes.land(true);
    h.printed = printed;
    h.scene = scene;
}

void SourceBank::chaseThaws(bool playing) noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        auto& h = heldPrints_[idx(t)];
        if (! playing)
            h.count = 0;
        if (h.thawing && types_[idx(t)] == notes::TrackType::Plugin && instruments_[idx(t)])
        {
            for (int i = 0; i < h.count; ++i)
                instruments_[idx(t)]->push(h.notes[i]);
            h.thawing = false;
        }
    }
}

void SourceBank::push(const notes::NoteEvent& e) noexcept
{
    const bool note = e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::Off;
    if (note && ! e.dry && ((divert_ >> e.track) & 1u) != 0)
        return; // the MIDI FX stage plays it (Engine::stepMidiFx)
    deliver(e);
}

void SourceBank::deliver(const notes::NoteEvent& e) noexcept
{
    const int t = e.track;
    auto& h = heldPrints_[idx(t)];
    if (h.printed || types_[idx(t)] == notes::TrackType::Plugin)
        h.observe(e);
    switch (types_[idx(t)])
    {
        case notes::TrackType::Sample: sample_[idx(t)].push(e); return;
        case notes::TrackType::Thru: return; // no notes: the input plays
        case notes::TrackType::Midi:
        case notes::TrackType::As1:
        case notes::TrackType::Plugin:
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
            {
                inst->push(e);
                return;
            }
            if (auto* sink = noteSinks_[idx(t)]; sink != nullptr)
                sink->push(e);
            return;
    }
}

void SourceBank::setType(int track, notes::TrackType type) noexcept
{
    auto& current = types_[idx(track)];
    if (type == current)
        return;
    if (current == notes::TrackType::Sample)
        sample_[idx(track)].stop();
    else if (current == notes::TrackType::Plugin && instruments_[idx(track)] != nullptr)
        instruments_[idx(track)]->allNotesOff(0); // its release tail still renders (render: sounding)
    else if (notes::isNoteTrack(current))
        if (auto* sink = noteSinks_[idx(track)]; sink != nullptr)
            sink->allNotesOff(0);
    current = type;
    thru_[idx(track)].setActive(type == notes::TrackType::Thru);
}

void SourceBank::setInput(int track, int inputCode) noexcept { thru_[idx(track)].setInput(inputCode); }

void SourceBank::setInstrument(int track, InstrumentSource* inst, bool fade) noexcept
{
    auto& cur = instruments_[idx(track)];
    if (cur == inst)
        return;
    forget(inst); // an instrument coming back while it fades takes over from where it is
    if (cur != nullptr && fade)
    {
        cur->allNotesOff(0);
        auto& f = fading_[idx(track)];
        if (auto* oldest = f[kFading - 1].source; oldest != nullptr && ctx_ != nullptr)
            oldest->drop(*ctx_);              // it is never rendered again: it lets go now, not when it is torn down
        for (int i = kFading - 1; i > 0; --i) // the oldest fade is dropped
            f[static_cast<std::size_t>(i)] = f[static_cast<std::size_t>(i - 1)];
        f[0] = {cur, ctx_ != nullptr ? ctx_->ppqStart : 0.0};
    }
    cur = inst;
}

void SourceBank::exchangeTracks(int a, int b) noexcept
{
    const auto i = idx(a), j = idx(b);
    if (i == j)
        return;
    sample_[i].exchange(sample_[j]);
    envelopes_.exchangeLanes(static_cast<int>(i), static_cast<int>(j));
    std::swap(thru_[i], thru_[j]);
    std::swap(types_[i], types_[j]);
    std::swap(instruments_[i], instruments_[j]);
    std::swap(fading_[i], fading_[j]);
    std::swap(heldPrints_[i], heldPrints_[j]);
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
bool renderInstrument(InstrumentSource& inst, const BlockContext& ctx, float* l, float* r, bool wrote) noexcept
{
    if (! wrote)
        return inst.render(ctx, l, r);
    alignas(16) float il[kBlockFrames];
    alignas(16) float ir[kBlockFrames];
    if (! inst.render(ctx, il, ir))
        return false;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] += il[i];
        r[i] += ir[i];
    }
    return true;
}
} // namespace

bool SourceBank::render(int track, const float* const* in, int numIn, float* l, float* r) noexcept
{
    const auto t = idx(track);
    bool wrote = sample_[t].render(l, r); // a SAMPLE note keeps fading after a type change
    if (thru_[t].render(in, numIn, l, r, wrote))
        wrote = true;
    static const BlockContext kIdle {};
    const BlockContext& ctx = ctx_ != nullptr ? *ctx_ : kIdle;
    if (auto* inst = instruments_[t];
        inst != nullptr && (types_[t] == notes::TrackType::Plugin || inst->sounding()))
        wrote = renderInstrument(*inst, ctx, l, r, wrote) || wrote;
    for (auto& f : fading_[t])
    {
        if (f.source == nullptr)
            continue;
        // Let the old scene's voices ring, with its sequencer stopped at the handoff.
        auto tail = ctx;
        tail.playing = tail.startedThisBlock = tail.stoppedThisBlock = false;
        tail.ppqStart = tail.ppqEnd = f.stopPpq;
        wrote = renderInstrument(*f.source, tail, l, r, wrote) || wrote;
        if (! f.source->sounding())
            f = {};
    }
    return wrote;
}
} // namespace engine::sources
