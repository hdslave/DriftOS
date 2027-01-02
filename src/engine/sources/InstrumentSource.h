// The source of a track whose audio comes from outside the engine (plan §5.2, §10.2): a PLUGIN track's instrument.
// The engine knows only this interface; plugin/adapters implements it over a CLAP instance (no SDK type crosses it).
//
// Lifetime: the object is handed to the engine with EngineBridge::install(InstallKind::Instrument, scene, track, …)
// and given back to the bridge's retire queue when it is replaced (the destroy function runs on the message thread).
// The engine keeps one per (scene, track); the current scene's are the track sources. At a scene switch the outgoing
// scene's instrument gets an all-notes-off and keeps rendering until it is silent (voices fade instead of choking),
// unless the incoming scene uses the same object. One whose track was muted is dropped instead (drop()): what nobody
// heard does not come out of the new scene's track.
//
// Every call below is on the audio thread (the fork-join helper for tracks of partition B): noexcept, no allocation,
// no lock, no system call.
#pragma once

#include "base/PluginClips.h"
#include "base/TrackFeed.h"

#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"

namespace engine::sources
{
// Borrowed for one render call, starting at its first frame. Null channels are silent.
struct LineInput
{
    const float* left = nullptr;
    const float* right = nullptr;
    base::TrackInputs tracks; // the other tracks it may listen to
};

// Position at the next render boundary. A held deck can still own the project
// clock while its position is unavailable. A free song supplies its own tempo.
struct DeckClock
{
    double ppq = -1, songBeat = 0, bpm = 0;
    double wrapped = 0; // quarters skipped backwards by a loop in the last block
    std::uint64_t started = 0; // first playing block, so arming SYNC late still respects start order
    bool synced = false;
};

class InstrumentSource : public notes::NoteSink
{
public:
    // One block (ctx.frames frames) into l/r (overwritten). The notes pushed since the last render are this block's,
    // in frame order. false = silent block (l/r untouched).
    virtual bool render(const BlockContext& ctx, float* l, float* r) noexcept = 0;
    // Only the current instrument gets the live pair and the tracks. Older instruments ignore them.
    virtual bool renderWithInput(const BlockContext& ctx, LineInput, float* l, float* r) noexcept
    {
        return render(ctx, l, r);
    }
    // Still producing sound (held notes or a tail): the engine keeps rendering a fading instrument while true.
    virtual bool sounding() const noexcept = 0;
    // A sequence can keep the internal clock through a rest. Sounding tails alone cannot.
    virtual bool playsSequence(bool hostPattern) const noexcept { return hostPattern; }
    // Read after both audio partitions have joined. CUE alone never leads.
    virtual bool deckPlaying(DeckClock* /*clock*/, bool /*includeFree*/) const noexcept { return false; }
    // Sampled for the UI after both audio partitions have joined.
    virtual bool deckPadHeld() const noexcept { return false; }
    // The engine renders this instrument no more although it may still sound (a fade-out pushed out by newer ones, a
    // muted track's at a scene switch): it lets go now, as in a last block (ctx: this block's context), ending what it
    // holds. Default: nothing to end.
    // DriftOS was stopped, before this block's notes are routed. `all`: the STOP that cuts what still sounds.
    virtual void transportStopped(bool all) noexcept { (void)all; }
    virtual void drop(const BlockContext& ctx) noexcept { (void)ctx; }
    // It adds the track's TRANSPOSE to every note it starts, one of its own sequence too: the router leaves it out of
    // the notes, and the current instrument is given the playing scene's value before it renders (a fading one is not,
    // so it keeps the one it had).
    virtual bool takesTranspose() const noexcept { return false; }
    virtual void setTranspose(int semitones) noexcept { (void)semitones; }
    // The code this instrument runs in: one key per loaded plug-in binary, the same for every instance of it (the
    // fork-join keeps the tracks of one binary on one thread in a block, engine/mix/TrackSlot). Null = not known: every
    // instrument with a null key is counted as one binary.
    virtual void syncClips(const base::ClipBlock&, int) noexcept {}
    virtual const void* library() const noexcept { return nullptr; }
};
} // namespace engine::sources
