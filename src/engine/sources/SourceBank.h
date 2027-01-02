// The 16 tracks' audio sources and the note sinks the NoteRouter drives (plan §5.2–5.3): per track a SampleInstrument
// (on the shared AmpEnvelopeBank lane of the track) and a ThruSource, and the track type that picks which one takes
// the notes. A type change fades the old source out and the new one in over 2 ms (TRK-002); note tracks (MIDI, AS-1,
// plugin) send their notes to the sink set with setNoteSink (none: dropped) and render no audio here, except an
// EXTERNAL MIDI (TrackType::As1) track with AUDIO IN on: its ThruSource plays that input (the synth's audio) as a
// THRU track's plays its SOURCE, while its notes go to the sink.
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
    void setTrackFeed(base::TrackFeed* feed) noexcept { feed_ = feed; } // what PLUGIN instruments hear tracks through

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
    // Before the block's notes: ends the PLUGIN notes whose own length (notes::OwnNotes) is over in this block. The Off
    // comes ahead of the block's others, so a key played again on its frame starts after it.
    void endOwnNotes() noexcept;
    // UNFREEZE while the transport plays carries the print on (SampleInstrument::beginCarry) until the block's pattern
    // top (Sequencer::top; frame −1: none) once the track's plug-in is there: the plug-in takes over on that frame, and
    // its transport starts there (a plug-in counting its own steps from PLAY comes in in step, as one following the
    // song position does). Until then it plays as if stopped: no steps (they are in the print, which they still gate
    // as a frozen track's, as a choke does), its live notes yes. Its block at the top is two calls
    // (BlockContext::offset): stopped up to the top, playing from it, the notes from the top on held back for the
    // second. A STOP, a locate, another scene, plug-in or track type ends the carry at once; a SAVE or a preset (the
    // plug-in's key changes, its instance does not) does not. A switch landing ends the print (it is the old
    // pattern's): one that starts the new pattern there (RESTART) is the top if the plug-in is there; one mid-pass
    // (CONTINUE, midPass) is not (a plug-in counting from PLAY would not be in step there): the plug-in waits for the
    // next pass to start. wrap, midPass: Sequencer::Top's.
    void handOver(int frame, double ppq, bool wrap, bool midPass, const BlockContext& ctx) noexcept;
    // After the block's notes (the router's, MIDI FX), before the tracks render (each on its own thread): a track
    // handing over in this block with no note of its own from the top on plays the notes held for it now.
    void finishHandovers() noexcept;
    bool carrying(int track) const noexcept { return carry_[idx(track)]; }
    // A panic on a frozen track's MIDI IN channel (MidiStage): the notes UNFREEZE would play on are over, as a live
    // track's are.
    void forgetHeld(int track) noexcept { heldPrints_[idx(track)].clear(); }
    int heldNotes(int track) const noexcept { return heldPrints_[idx(track)].count; } // what UNFREEZE would play on
    void setInput(int track, int inputCode) noexcept override;
    // EXTERNAL MIDI AUDIO IN (model/InputCodes.h kSynthInput*): on a TrackType::As1 track, OFF is silent, else the input
    // plays (a 2 ms fade in or out, a crossfade between inputs, as THRU SOURCE changes).
    void setSynthInput(int track, int mode) noexcept override;
    // 2000 MODE (project.mode2000): every SAMPLE track's voice reads a repitched sample by linear interpolation
    // instead of Hermite, from its next note (a sounding note keeps the reader it started with), and its notes play
    // the 2000 amp envelope (AmpEnvelopeBank.h) from the next one on.
    void setMode2000(bool on) noexcept;
    void setStockPlayback(bool on) noexcept;
    void setNoteSink(int track, notes::NoteSink* sink) noexcept { noteSinks_[idx(track)] = sink; }
    // The PLUGIN track's instrument (null = none). fade: the old one fades out (scene switch); else it is dropped
    // at once (it is being retired). The engine calls forget() for an object it no longer holds anywhere.
    // heard = false: the old scene had the track muted, so nothing of it may come out of the new scene's: the old
    // instrument, and any still fading, lets go unheard (InstrumentSource::drop) as the track renders next.
    void setInstrument(int track, InstrumentSource* inst, bool fade, bool heard = true) noexcept;
    // The tracks muted with MUTE MODE = STOP STEPS in this block (Mixer::stepsMuted), before they render: a PLUGIN
    // track's plug-in plays them with the transport stopped, so that a sequence of its own stops with the steps. It
    // starts at the song position once the track is unmuted.
    void setStepsMuted(std::uint16_t tracks) noexcept { stepsMuted_ = tracks; }
    // The PLUGIN tracks whose plug-in adds TRANSPOSE itself (InstrumentSource::takesTranspose), and the value of the
    // track's current one. Before the block's notes are routed.
    std::uint16_t ownTranspose() const noexcept;
    void setTranspose(int track, int semitones) noexcept
    {
        if (auto* inst = instruments_[idx(track)]; inst != nullptr)
            inst->setTranspose(semitones);
    }
    void transportStopped(bool all) noexcept // the playing scene's DECK tracks stop too
    {
        for (auto* inst : instruments_)
            if (inst != nullptr)
                inst->transportStopped(all);
    }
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
    bool render(int track, const float* const* in, int numIn, float* l, float* r,
                voice::LayerRead* layer = nullptr) noexcept;

    notes::TrackType type(int track) const noexcept { return types_[idx(track)]; }
    // Use the selected input, independent of level, mute and the THRU source's short fade out.
    std::uint16_t midiOnlyMask() const noexcept { return midiOnly_; }
    bool sounding(int track) const noexcept;
    // No source needs this block, including handovers and pending events. Once true it stays so, without asking the
    // tracks again, until something reaches one of them: a note, a change of type or input, or any of the accessors
    // below that can change a source. The engine's thread, outside the tracks' parallel render.
    bool renderIdle() noexcept;
    SampleInstrument& sample(int track) noexcept
    {
        settled_ = false;
        return sample_[idx(track)];
    }
    const SampleInstrument& sample(int track) const noexcept { return sample_[idx(track)]; }
    ThruSource& thru(int track) noexcept
    {
        settled_ = false;
        return thru_[idx(track)];
    }
    const ThruSource& thru(int track) const noexcept { return thru_[idx(track)]; }
    mod::AmpEnvelopeBank& envelopes() noexcept
    {
        settled_ = false;
        return envelopes_;
    }
    const mod::AmpEnvelopeBank& envelopes() const noexcept { return envelopes_; }
    // SCALE's pads over one block (SampleInstrument): they listen to the track's notes and wake nothing themselves.
    void beginScalePadHits(int track, std::span<const std::int8_t> padSemitones) noexcept
    {
        sample_[idx(track)].beginScalePadHits(padSemitones);
    }
    std::uint16_t endScalePadHits(int track) noexcept { return sample_[idx(track)].endScalePadHits(); }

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
    std::int64_t frameOf(int frame) const noexcept; // of this block, on the engine's clock
    void routeThru(int track) noexcept; // the ThruSource's input and whether it plays, from the type and inputs
    void toInstrument(int track, InstrumentSource& inst, const notes::NoteEvent& e) noexcept; // or held back (handOver)
    void chase(int track) noexcept; // the notes held for UNFREEZE onto the track's plug-in, at the handover's frame
    void handOverNow(int track) noexcept; // the top's first note, or finishHandovers: the held notes first
    bool renderHandover(int track, InstrumentSource& inst, const BlockContext& ctx, float* l, float* r,
                        bool wrote, LineInput input) noexcept;
    void endCarry(int track) noexcept; // at once (cancelCarry)
    void withhold(int track, std::int32_t id) noexcept;
    bool withheld(int track, std::int32_t id) noexcept; // and forgets it
    bool tracksIdle() const noexcept;                  // renderIdle's question, asked of every track
    bool holds(int track) const noexcept;              // held_'s question, asked of one track
    std::uint16_t divert_ = 0, stepsMuted_ = 0;
    bool settled_ = false; // every track said it is idle, and nothing has reached one since
    bool held_ = true;     // a held print, a thaw, a carry, a handover or a withheld note may exist (chaseThaws)
    // A sounding note of a PLUGIN track: the trigger that started it (the router's noteId), its own id and pitch, and
    // the frame a chord note shorter than its trigger ends on (kWithTrigger: the trigger's Off ends it).
    static constexpr std::int64_t kWithTrigger = INT64_MAX;
    struct PluginNote
    {
        std::int64_t endsAt = kWithTrigger;
        std::int32_t owner = notes::kNoNote, id = notes::kNoNote;
        std::uint32_t order = 0; // of its trigger: the oldest goes first
        std::int8_t semitones = 0;
        std::uint8_t track = 0, channel = 0;
        notes::NoteSource source = notes::NoteSource::Pad; // its Off says the same
    };
    std::array<PluginNote, kPluginNotes> pluginNotes_ {};
    std::array<std::uint8_t, kTracks> pluginNotesOf_ {}; // per track
    int numPluginNotes_ = 0;
    std::int64_t nextOwnEnd_ = kWithTrigger; // no note's endsAt comes before it
    // The ids of a chord's further notes: 0x60000000 …, apart from the router's (1 …) and the MIDI FX stage's
    // (0x40000001 …), which reach the same instrument.
    std::uint32_t pluginNoteSeq_ = 0, pluginOrder_ = 0;
    const notes::PluginPlaySource* pluginPlay_ = nullptr;
    struct FadingInstrument
    {
        InstrumentSource* source = nullptr;
        double stopPpq = 0.0;
        bool heard = true; // false: it lets go in its next render, unheard
    };
    static std::size_t idx(int track) noexcept { return static_cast<std::size_t>(track & (kTracks - 1)); }

    // A PLUGIN track's step notes as its plug-in would be sounding them, kept on while the track is frozen (its scene
    // image plays the steps as a SAMPLE track's) for UNFREEZE to play on (chaseThaws): the triggers whose Off has not
    // come, in the order they started, less the oldest that playPlugin would have ended to make room. Only note data
    // is retained. Lock pointers belong to one installed pattern: each note's keys (its step's NOTE and PITCH locks)
    // and its own lengths are worked out as it starts.
    struct HeldPrint
    {
        std::array<notes::NoteEvent, kPluginNotesPerTrack> notes{};
        std::array<notes::PluginPlay, kPluginNotesPerTrack> plays{};
        std::array<std::uint8_t, kPluginNotesPerTrack> keys{}; // the keys each plays
        std::array<std::int64_t, kPluginNotesPerTrack> starts{}; // its frame: a shorter note of it may be over
        int count = 0, keysHeld = 0, scene = -1;
        bool printed = false, thawing = false;
        std::uint64_t pluginKey = 0; // the track's plug-in at its last freezeState
        // The keys it resolved for an On or Half it keeps (to play the trigger with), else null.
        const notes::PluginPlay* observe(const notes::NoteEvent&, const SourceBank& bank) noexcept;
        void erase(int i) noexcept;
        void clear() noexcept { count = keysHeld = 0; }
    };
    std::array<HeldPrint, kTracks> heldPrints_{};
    // handOver: the tracks carrying their print (pending: until freezeState says it is UNFREEZE), and per track the
    // frame of this block's handover (−1: none), its PPQ, and the notes held back for the call from it.
    std::array<bool, kTracks> carry_ {}; // one per track: tracks render in parallel, each ends its own (render())
    std::uint16_t pendingCarry_ = 0;
    std::array<int, kTracks> split_ {};
    std::array<double, kTracks> splitPpq_ {};
    struct HeldBack
    {
        std::array<notes::NoteEvent, 4 * kPluginNotesPerTrack> events {};
        int count = 0, chased = 0; // events[0, chased): what chase() played
    };
    std::array<HeldBack, kTracks> heldBack_ {};
    // A MIDI FX chain's notes kept from a carrying track's plug-in (deliver): their Offs, whenever they come, too.
    struct Withheld
    {
        std::array<std::int32_t, kPluginNotesPerTrack> ids {};
        int count = 0, next = 0; // full: the next one written over
    };
    std::array<Withheld, kTracks> withheld_ {};
    mod::AmpEnvelopeBank envelopes_;
    std::array<SampleInstrument, kTracks> sample_;
    std::array<ThruSource, kTracks> thru_ {};
    std::array<std::uint8_t, kTracks> thruCode_ {};  // THRU SOURCE (model/InputCodes.h code)
    std::uint16_t midiOnly_ = 0; // maintained with the THRU routing
    std::array<std::uint8_t, kTracks> synthInput_ {}; // EXTERNAL MIDI AUDIO IN (kSynthInput*)
    std::array<notes::TrackType, kTracks> types_ {};
    std::array<notes::NoteSink*, kTracks> noteSinks_ {};
    std::array<InstrumentSource*, kTracks> instruments_ {};
    std::array<std::array<FadingInstrument, kFading>, kTracks> fading_ {};
    const BlockContext* ctx_ = nullptr;
    base::TrackFeed* feed_ = nullptr;
};
} // namespace engine::sources
