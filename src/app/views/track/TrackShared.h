// What the Track area's parts share (app/views/TrackArea.cpp registers them): the app context, the UI's selection as
// 0-based indices, and the small session state the screens' commands set that the model does not keep (the shown
// bar, the step entry's trigger type). One per GUI; message thread only.
#pragma once

#include "app/UiRouter.h"
#include "app/views/track/SamplePick.h"
#include "engine/notes/NoteRouter.h"
#include "gui/core/UiState.h"
#include "model/Enums.h"

#include "base/Limits.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dsp
{
struct SampleBuffer;
}
namespace edit
{
class CommandBus;
}

namespace model
{
struct Project;
enum class MidiControlMode : std::uint8_t;
}

namespace app::track
{
class FxKeys;
struct Shared;

// The note a finger holds on a screen (note.audition, slice.play): one at a time. It is always released: with the
// finger, or as a popup opens, or the screen, scene or track changes (update, every UI frame).
class TouchNote
{
public:
    explicit TouchNote(const Shared& s) noexcept : sh_(s) {}
    // Plays `note` on the selected track. False: refused, or the note before it could not be let go yet.
    bool press(engine::notes::LiveNote note);
    void release();
    void update();

private:
    const Shared& sh_;
    engine::notes::LiveNote held_; // velocity 0 = none
    std::uint32_t popupSerial_ = 0;
    std::string_view screen_;
    bool releasePending_ = false; // the queue was full: tried again on the next UI frame
};

struct Shared
{
    explicit Shared(AppContext& c) noexcept : ctx(c) {}
    AppContext& ctx;

    // The selection (0-based); without a shell: scene / pattern of the project, track 0.
    int scene() const noexcept;
    int pattern() const noexcept;
    int track() const noexcept;
    edit::CommandBus& bus() const noexcept { return *ctx.bus; }
    const model::Project& project() const noexcept;
    // The selected track's step (1–length), or zero when this scene and pattern are not playing.
    int playStep(int length) const noexcept;
    // Continuous MOTION lanes run on the pattern clock, independently of the track's step order.
    int patternStep(int length, float* fraction) const noexcept;
    // BAR MODE (model/BarMode.h): the most steps a pattern plays and shows (64 in 4 BARS), and a pattern's length so.
    int maxSteps() const noexcept;
    int playedSteps(int length) const noexcept;
    // The buffer track `track` (0-based) of the current scene plays now (null: no library, nothing loaded yet).
    const dsp::SampleBuffer* buffer(int track) const noexcept;
    // A toast on the shell (none in tests without one).
    void toast(std::string_view text) const;
    // The screen saver has blanked the screen (nothing drawn is seen: a plug-in's canvas need not render).
    bool screenBlank() const noexcept;

    // The track (0-based) whose sample the wave screens' audition plays, and whether it loops; −1 = none asked for.
    int auditionTrack = -1;
    const dsp::SampleBuffer* auditionBuffer = nullptr; // what it plays (compared, never read)
    bool auditionLoop = false;

    TouchNote touchNote {*this};
    // BROWSE chooses files for a plug-in while this is set (the screen "plugin.browse").
    std::optional<SamplePick> pick;
    void endPick();

    // The effects' key layer (set by registerEffects): MOTION and LFO name FX knobs with it.
    const FxKeys* fx = nullptr;
};

// Area parts (one file each under app/views/track/).
void registerChords(UiRouter&, Shared&);
void registerSequence(UiRouter&, Shared&);
void registerEffects(UiRouter&, Shared&);
void registerPluginFreeze(UiRouter&, Shared&);
void registerPlugins(UiRouter&, Shared&);
void registerPluginPage(UiRouter&, Shared&); // the PLUGIN page and a PLUGIN track's encoders (PluginPage.cpp)
void exportSlink(Shared&); // plugin.slinkExport: the selected Slink's own line as steps (SlinkExport.cpp)
void registerBrowse(UiRouter&, Shared&);
void registerMotion(UiRouter&, Shared&);
void registerPluginClips(UiRouter&, Shared&);
void registerSlices(UiRouter&, Shared&);
void registerSliceFiles(UiRouter&, Shared&); // SLICE's SAVE AS WAV FILES (SliceFiles.cpp)
void registerLfo(UiRouter&, Shared&);
void registerRouting(UiRouter&, Shared&);
void registerTrackMisc(UiRouter&, Shared&); // samples, midi.outChannels
void registerMidiGuides(UiRouter&, Shared&);
void registerSynthPresets(UiRouter&, Shared&);
void assignMidiControl(Shared&, int page, int column, model::MidiControlMode mode, int number,
                       std::string_view name, std::optional<int> defaultValue = std::nullopt);
void registerSampling(UiRouter&, Shared&);
void registerMidiFx(UiRouter&, Shared&); // MIDI FX slots, MIDI FX OFF, FREEZE TO PATTERN (MidiFx.cpp)
void registerSendHint(UiRouter&, Shared&); // a toast when a SEND AMOUNT modulation cannot be heard (SendHint.cpp)
void registerDeck(UiRouter&, Shared&); // DECK tracks: deck.view and the deck.* commands (Deck.cpp)
void registerTrackLive(UiRouter&, Shared&); // the heard VOLUME, PAN, SEND and PITCH as live values (TrackLive.cpp)
} // namespace app::track
