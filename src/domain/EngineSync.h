// The one model → engine forwarder (plan §3, §4.3, §5.1): the CommandBus apply hook. Every edit reaches the engine
// through here, as typed parameter messages for parameter changes and as rebuilt plain images for structural ones:
//
//   ParamChange (id, scope)          → EngineBridge::setParam(id, scope, value now in the model)
//   Structure::Project               → installProject: 16 SceneImages, every playable pattern and motion set, the
//                                      arrangement, no pattern chain, every project / scene / track parameter, the
//                                      samples (hook)
//   Addressed Effect                  → one FX slot snapshot, preserving unrelated live state
//   Addressed LfoTarget              → one track's LFO parameters and matrix routes
//   Scene / Track / other Effect     → that scene's SceneImage (+ FX instance prefetch, D7)
//   MIDI controls, MIDI FX, insert order and plug-in state → the addressed track only
//   AnalogFilter / Slices            → routing config for the scene / slice map via the sample hook
//   Pattern / Cells / Locks          → that pattern's PatternData (whole edits also update length and masks)
//   PatternMidiProgram               → that pattern's PatternData
//   Motion                           → the scene's motion sets
//   Arrangement                      → the ArrangementPlan, with how its rows moved (model::RowEdit)
//   TrackExchange (two tracks swapped) → one bundle: the scene's image, its 16 patterns and motion sets, which the
//                                      engine applies in one block with the move of what it holds for the two tracks
//                                      (EngineBridge::installTrackExchange); the exchange hooks move the hosts'
//                                      records (loaded samples, slice tables, plug-ins), so nothing is reloaded. When
//                                      the bundle cannot be posted, the scene is installed as for a Track change and
//                                      the two tracks' samples load again.
//   Sample                           → the sample hook for every track of the scope (the app's library loads it)
//                                      and the region parameters for an individual track assignment
//   Masks                            → the pattern's mute and solo masks alone (ControlId::PatternMasks)
//   MidiSettings                     → bank/program scope (the MIDI host handles channels and filters)
//   Name, Ribbon, MidiLearn           → nothing in the engine (the GUI, the surface and the MIDI layer read them)
//
// Message thread only. A full bridge queue drops nothing silently: failures are counted (stats()) and the next
// installProject (or the same edit again) repairs the engine state.
#pragma once

#include "base/Limits.h"
#include "edit/ChangeSet.h"
#include "model/RowEdit.h"

#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace model
{
struct Project;
}

namespace engine
{
namespace bridge
{
class EngineBridge;
}
namespace fxbank
{
class FxSlotBank;
}
namespace scene
{
struct SceneImage;
}
} // namespace engine

namespace domain
{
class EngineSync
{
public:
    // The sample of (scene 0–15, track 0–15) must be (re)loaded: the app's library resolves the track's sample id
    // through the project's pool and installs the decoded buffer with EngineBridge::installSample when it is ready.
    using SampleHook = std::function<void(const model::Project&, int scene, int track)>;

    EngineSync(engine::bridge::EngineBridge& bridge, const engine::fxbank::FxSlotBank& fx) noexcept;

    void setSampleHook(SampleHook hook) { sampleHook_ = std::move(hook); }
    // Tracks `a` and `b` of `scene` exchanged lanes in the engine (after its bundle was posted, before anything else
    // of the change): a host moves what it holds for them. Returns an id for removeExchangeHook. A hook added with
    // `unposted` runs instead for an exchange the model made but whose bundle could not be posted (the engine
    // installs the scene again, its tracks' state stays on the old lanes).
    using ExchangeHook = std::function<void(int scene, int a, int b)>;
    int addExchangeHook(ExchangeHook hook, bool unposted = false);
    void removeExchangeHook(int id);
    void setQuirkMask(std::uint32_t mask) noexcept { quirkMask_ = mask; }
    // BAR MODE (model/BarMode.h): the most steps a pattern plays (64 in 4 BARS). A change installs again what holds a
    // pattern's length (every scene image, pattern, motion set and the arrangement); false = it was already so.
    bool setMaxPatternSteps(const model::Project& project, int steps);
    // The same before anything is installed (start-up): the cap alone, so the first install is already capped.
    void startMaxPatternSteps(int steps) noexcept;
    int maxPatternSteps() const noexcept { return maxSteps_; }

    // The CommandBus apply hook.
    void apply(const edit::ChangeSet& changes, const model::Project& project);
    // Everything of the project (open, new, import, a resync after a dropped message).
    void installProject(const model::Project& project);

    void installScene(const model::Project& project, int scene);
    void installFxSlot(const model::Project& project, int scene, int slot);
    void installPattern(const model::Project& project, int scene, int pattern, int printTrack = -1,
                        bool updateSettings = false);
    void installMotion(const model::Project& project, int scene, std::uint64_t mask = UINT64_MAX);
    // `edits`: how the rows moved since the last call, in order.
    void installArrangement(const model::Project& project, std::span<const model::RowEdit> edits = {});
    // The bundle of an exchange (the project as it is after it). False = not posted (counted as failed).
    bool installExchange(const model::Project& project, const edit::TrackExchange& exchange);
    void sendParam(const model::Project& project, const edit::ParamChange& change);
    // Fresh offline engine. Loop one pattern with its choke peers, without samples, FX or arrangement.
    void installPrintScene(const model::Project& project, int scene, int pattern, int track, double bpm);
    void sendMasks(const model::Project& project, int scene, int pattern); // a pattern's mute and solo masks
    // DRUM MACHINE: a track's drums and notes, if it has the mode on or was just switched. The players the image's kits
    // need, and both tracks' when an exchange moves one.
    void sendDrumKit(const model::Project& project, int scene, int track, bool switched = false);
    void sendSounds(const model::Project& project, int scene, int track); // engine::scene::soundsOf
    void makeDrumMachines(const engine::scene::SceneImage& image, int a = 0, int b = 0);

    struct Stats
    {
        std::uint64_t params = 0, scenes = 0, patterns = 0, motions = 0, arrangements = 0, samples = 0, exchanges = 0;
        std::uint64_t fxSlots = 0, modulations = 0, controls = 0;
        std::uint64_t failed = 0; // a bridge queue was full: the state is repaired by the next installProject
    };
    const Stats& stats() const noexcept { return stats_; }

private:
    void installModulation(const model::Project& project, int scene, int track);
    void sendAllParams(const model::Project& project, int printScene = -1, double bpm = 0);
    void sendMidiProgramScope(const model::Project& project);

    engine::bridge::EngineBridge& bridge_;
    const engine::fxbank::FxSlotBank& fx_;
    SampleHook sampleHook_;
    struct Hook
    {
        int id = 0;
        bool unposted = false;
        ExchangeHook run;
    };
    std::vector<Hook> exchangeHooks_;
    int nextHook_ = 0;
    std::vector<model::RowEdit> rowEdits_; // of a plan that could not be posted: the next one carries them
    std::uint32_t quirkMask_ = 0;
    int maxSteps_ = base::kStepsPerPattern;
    Stats stats_ {};
};
} // namespace domain
