// The 16 tracks' audio sources and the note sinks the NoteRouter drives (plan §5.2–5.3): per track a SampleInstrument
// (on the shared AmpEnvelopeBank lane of the track) and a ThruSource, and the track type that picks which one takes
// the notes. A type change fades the old source out and the new one in over 2 ms (TRK-002); note tracks (MIDI, AS-1,
// plugin) send their notes to the sink set with setNoteSink (none: dropped) and render no audio here.
#pragma once

#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteRouter.h"
#include "engine/notes/PluginPlay.h"
#include "engine/BlockContext.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SampleInstrument.h"
#include "engine/sources/ThruSource.h"

#include <array>
#include <cstdint>

namespace engine::sources
{
class SourceBank final : public notes::TrackSinks
{
public:
    SourceBank() noexcept;
    ~SourceBank() override;
    SourceBank(const SourceBank&) = delete;
    SourceBank& operator= (const SourceBank&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);
    void setContext(const BlockContext* ctx) noexcept { ctx_ = ctx; } // the engine's block context (render reads it)

    // ---- audio thread ----
    void push(const notes::NoteEvent&) noexcept override;
    // MIDI FX (engine/notes/mfx): the PLUGIN tracks whose notes a chain plays this block. push() leaves their On, Half
    // and Off to the stage (a pattern's dry steps excepted), which sends what the chain plays through pushGenerated().
    // A track that starts being diverted ends the notes it plays directly: their Offs would go to the chain.
    void setNoteDivert(std::uint16_t tracks) noexcept;
    void pushGenerated(const notes::NoteEvent& e) noexcept { deliver(e, false); }
    // PLUGIN tracks: who says what a trigger plays (null: note 60 + the event's semitones, alone). An On pushed by
    // the router then plays NOTE … NOTE4, each note remembered until the Off of the trigger that started it, which
    // ends every one of them on its own key. A track remembers kPluginNotesPerTrack notes: one more ends the track's
    // oldest trigger first (a note nothing ever ends, as the touch strip's REPEAT plays, cannot use the room up).
    // pushGenerated() passes what it is given (the chain's notes are final).
    void setPluginPlay(const notes::PluginPlaySource* source) noexcept { pluginPlay_ = source; }
    int pluginNotesHeld() const noexcept { return numPluginNotes_; }
    void setType(int track, notes::TrackType) noexcept override;
    // The track as the scene's image has it (Engine::activateScene): printed (it plays its print), a PLUGIN track, and
    // its plug-in's key (scene::TrackImage::pluginKey).
    void freezeState(int scene, int track, bool printed, bool plugin, std::uint64_t pluginKey) noexcept;
    void chaseThaws(bool playing) noexcept;
    // A panic on a frozen track's MIDI IN channel (MidiStage): the notes UNFREEZE would play on are over, as a live
    // track's are.
    void forgetHeld(int track) noexcept { heldPrints_[idx(track)].clear(); }
    int heldNotes(int track) const noexcept { return heldPrints_[idx(track)].count; } // what UNFREEZE would play on
    void setInput(int track, int inputCode) noexcept override;
    void setNoteSink(int track, notes::NoteSink* sink) noexcept { noteSinks_[idx(track)] = sink; }
    // The PLUGIN track's instrument (null = none). fade: the old one fades out (scene switch); else it is dropped
    // at once (it is being retired). The engine calls forget() for an object it no longer holds anywhere.
    void setInstrument(int track, InstrumentSource* inst, bool fade) noexcept;
    void forget(const InstrumentSource* inst) noexcept;
    // Track exchange (Engine::exchangeTracks, current scene): tracks a and b swap what sounds on them, the sample
    // instrument with its envelope lane, the thru source, the instrument and the ones still fading, and the type, so
    // each goes on unbroken on the other lane. The note sinks stay with the lanes (the app binds them per lane).
    void exchangeTracks(int a, int b) noexcept;
    InstrumentSource* instrument(int track) const noexcept { return instruments_[idx(track)]; }
    int fadingInstruments(int track) const noexcept;
    // The i-th instrument still fading on the track (0 ≤ i < kFading; null = none in that place).
    InstrumentSource* fading(int track, int i) const noexcept
    {
        return fading_[idx(track)][static_cast<std::size_t>(i)].source;
    }
    // One block of track t into l/r (overwritten); in[0 … numIn) the engine's input channels. false = silent.
    bool render(int track, const float* const* in, int numIn, float* l, float* r) noexcept;

    notes::TrackType type(int track) const noexcept { return types_[idx(track)]; }
    bool sounding(int track) const noexcept;
    SampleInstrument& sample(int track) noexcept { return sample_[idx(track)]; }
    const SampleInstrument& sample(int track) const noexcept { return sample_[idx(track)]; }
    ThruSource& thru(int track) noexcept { return thru_[idx(track)]; }
    mod::AmpEnvelopeBank& envelopes() noexcept { return envelopes_; }

    static constexpr int kFading = 2; // instruments fading out per track (an older one is dropped: drop())

    static constexpr int kPluginNotesPerTrack = 32; // a PLUGIN track's remembered notes (eight four-note chords)
    static constexpr int kPluginNotes = kTracks * kPluginNotesPerTrack;

private:
    void deliver(const notes::NoteEvent&, bool resolve) noexcept;
    notes::PluginPlay resolvePlugin(const notes::NoteEvent&) const noexcept;
    void playPlugin(const notes::NoteEvent&, InstrumentSource&, const notes::PluginPlay* resolved = nullptr) noexcept;
    // Ends the notes `owner` started on `track` (owner kNoNote: all of the track's) with `end` (an Off or a Choke,
    // for its frame and velocity), each on its own id, key and channel. False = none.
    bool endPluginNotes(int track, std::int32_t owner, notes::NoteEvent end, InstrumentSource& inst) noexcept;
    void forgetPluginNotes(int track) noexcept;
    std::uint16_t divert_ = 0;
    // A sounding note of a PLUGIN track: the trigger that started it (the router's noteId), its own id and pitch.
    struct PluginNote
    {
        std::int32_t owner = notes::kNoNote, id = notes::kNoNote;
        std::uint32_t order = 0; // of its trigger: the oldest goes first
        std::int8_t semitones = 0;
        std::uint8_t track = 0, channel = 0;
    };
    std::array<PluginNote, kPluginNotes> pluginNotes_ {};
    std::array<std::uint8_t, kTracks> pluginNotesOf_ {}; // per track
    int numPluginNotes_ = 0;
    // The ids of a chord's further notes: 0x60000000 …, apart from the router's (1 …) and the MIDI FX stage's
    // (0x40000001 …), which reach the same instrument.
    std::uint32_t pluginNoteSeq_ = 0, pluginOrder_ = 0;
    const notes::PluginPlaySource* pluginPlay_ = nullptr;
    struct FadingInstrument
    {
        InstrumentSource* source = nullptr;
        double stopPpq = 0.0;
    };
    static std::size_t idx(int track) noexcept { return static_cast<std::size_t>(track & (kTracks - 1)); }

    // A PLUGIN track's step notes as its plug-in would be sounding them, kept on while the track is frozen (its scene
    // image plays the steps as a SAMPLE track's) for UNFREEZE to play on (chaseThaws): the triggers whose Off has not
    // come, in the order they started, less the oldest that playPlugin would have ended to make room. Only note data
    // is retained. Lock pointers belong to one installed pattern: each note's keys (its step's NOTE and PITCH locks)
    // are worked out as it starts.
    struct HeldPrint
    {
        std::array<notes::NoteEvent, kPluginNotesPerTrack> notes{};
        std::array<notes::PluginPlay, kPluginNotesPerTrack> plays{};
        std::array<std::uint8_t, kPluginNotesPerTrack> keys{}; // the keys each plays
        int count = 0, keysHeld = 0, scene = -1;
        bool printed = false, thawing = false;
        std::uint64_t pluginKey = 0; // the track's plug-in at its last freezeState
        // The keys it resolved for an On or Half it keeps (to play the trigger with), else null.
        const notes::PluginPlay* observe(const notes::NoteEvent&, const SourceBank& bank) noexcept;
        void erase(int i) noexcept;
        void clear() noexcept { count = keysHeld = 0; }
    };
    std::array<HeldPrint, kTracks> heldPrints_{};
    mod::AmpEnvelopeBank envelopes_;
    std::array<SampleInstrument, kTracks> sample_;
    std::array<ThruSource, kTracks> thru_ {};
    std::array<notes::TrackType, kTracks> types_ {};
    std::array<notes::NoteSink*, kTracks> noteSinks_ {};
    std::array<InstrumentSource*, kTracks> instruments_ {};
    std::array<std::array<FadingInstrument, kFading>, kTracks> fading_ {};
    const BlockContext* ctx_ = nullptr;
};
} // namespace engine::sources
