// The Frame area's views and commands (app/views/Areas.h): MIXER (bus FX names, the bus page), ANALOG FILTER (afs.*),
// ARRANGER (rows, every arranger.* command, edit.undo / redo), SCENE MANAGER (the sceneManager view and its scene /
// pattern / steps / track edits, scene.queue to the engine's switcher with the selection following the switch),
// BPM/QUANTIZE; PROJECT (app/views/frame/ProjectViews.cpp) and RENDER AUDIO (app/views/frame/RenderViews.cpp). The
// edits are domain:: operations through the CommandBus; this file only translates UiCommand ↔ domain and fills views.
#include "app/AnalogFilterCv.h"
#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "app/views/frame/FrameParts.h"
#include "domain/Arrangement.h"
#include "domain/FrameOps.h"
#include "domain/FxEdits.h"
#include "domain/InputBpm.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/TouchStripView.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/widgets/Message.h"
#include "model/BarMode.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace app
{
namespace
{
namespace arr = domain::arrangement;
namespace sc = domain::scenes;
using gui::UiCommand;
using SwitchMsg = engine::bridge::SwitchMsg;
using SwitchOp = engine::bridge::SwitchOp;

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

// The ANALOG FILTER SLOT's keys (gui/screens/mixer/Afs.h) and the unit's filter board. ACTIVE, INSERT TRACK and INSERT
// ORDER are the model's analog filter send of the current scene (domain::frame::afsOf; the engine reads them from the
// scene images: engine::scene::afsConfigOf). DRIVE and HP CUTOFF follow the panel's pots (kept for the session, as on
// the reference: the pots are the values): DRIVE goes to the engine, HP CUTOFF to the board's DAC. afs.ping asks the
// engine to measure the loop; afs.latency is its last result. frame() writes HP CUTOFF CV if there is no CV worker.
// The SP-16 keeps its selector in the normal send/return position while the engine handles ACTIVE. On a computer, use the
// interface pairs of AFS SEND / AFS RETURN (UTILITY › OUTPUT CHANNEL MAP).
class AfsValues final : public gui::ParamSource
{
public:
    explicit AfsValues(AppContext& c) noexcept : c_(c) {}
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::afsColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
    {
        const auto& a = domain::frame::afsOf(c_.bus->project(), scene());
        const auto cfg = engine::scene::afsConfigOf(a);
        if (key == "afs.active")
            return (control_.highpass >= 0 ? control_.active : a.enabled) ? 1.0f : 0.0f;
        if (key == "afs.insertTrack")
            return static_cast<float>(cfg.track + 1);
        if (key == "afs.insertOrder")
            return cfg.postFx ? 1.0f : 0.0f;
        if (key == "afs.processor")
            return 0.0f; // EXTERNAL: the analog filter itself (no digital model)
        if (key == "afs.latency")
            return c_.engine != nullptr ? static_cast<float>(c_.engine->feed().afsLatency) : 0.0f;
        if (key == "afs.loop") // 1 = the send and the return are there
            return c_.engine != nullptr && c_.engine->feed().afsLoop ? 1.0f : 0.0f;
        if (const auto it = memory_.find(key); it != memory_.end())
            return it->second;
        const auto* p = gui::screens::afsParam(key);
        return p != nullptr ? p->defaultValue : 0.0f;
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        const auto* p = gui::screens::afsParam(key);
        if (p == nullptr)
            return;
        value = std::clamp(value, p->column.minValue, p->column.maxValue);
        const int v = static_cast<int>(value + 0.5f);
        if (key == "afs.ping")
        {
            if (c_.engine != nullptr)
                c_.engine->bridge().control(engine::bridge::ControlId::AfsPing, 0.0f);
            memory_[std::string(key)] = value;
            return;
        }
        if (key == "afs.latency" || key == "afs.processor" || key == "afs.loop")
            return; // a measurement / a fact, not a setting
        if (key == "afs.drive" || key == "afs.hpCutoff")
        {
            memory_[std::string(key)] = value;
            if (key == "afs.hpCutoff" && c_.analogCv != nullptr)
                c_.analogCv->setPanelCutoff(v);
            if (key == "afs.drive" && c_.engine != nullptr)
                c_.engine->bridge().control(engine::bridge::ControlId::AfsDrive, static_cast<float>(v));
            return;
        }
        auto a = domain::frame::afsOf(c_.bus->project(), scene());
        const auto cfg = engine::scene::afsConfigOf(a);
        const auto order = [&a](bool post) {
            a.routeMode = post ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
            a.sendMode = post ? 1 : 0; // the stock send mode (PreFx / PostFx) says the same
        };
        if (key == "afs.active")
        {
            a.enabled = v != 0;
            a.routeMode = a.route();
        }
        else if (key == "afs.insertTrack")
        {
            a.sendTrack = v - 1;
            if (v == 0)
                a.routeMode = model::AfsRouteMode::Master;
            else
                order(cfg.postFx);
        }
        else if (key == "afs.insertOrder")
        {
            if (cfg.track < 0)
                return; // MASTER has no order (the row is greyed)
            order(v != 0);
        }
        else
            return; // LP CUTOFF / RESONANCE: analog pots only, nothing reads them
        c_.bus->execute(domain::frame::setAfs(c_.bus->project(), scene(), a, key == "afs.insertTrack"));
    }

    // The button edits the scene even while an insert supplies the displayed ACTIVE state.
    void toggleActive()
    {
        const bool active = domain::frame::afsOf(c_.bus->project(), scene()).enabled;
        set("afs.active", 0, active ? 0.0f : 1.0f);
    }

    // Every UI frame: the board and the computer's loop pairs follow.
    void frame()
    {
        if (c_.engine == nullptr)
            return;
        const auto feed = c_.engine->feed();
        control_ = feed.afsFx;
        if (auto* board = c_.analogLoop)
        {
            if (c_.analogCv == nullptr)
            {
                // Encoders edit the panel setting even while the insert owns the DAC.
                const auto cutoff = control_.highpass >= 0 ? control_.highpass : std::lround(get("afs.hpCutoff", 0));
                (void) board->setHighpassCv(static_cast<std::uint16_t>(cutoff)); // the next frame writes again
            }
        }
        else if (c_.settings != nullptr)
            c_.engine->setLoopPairs(static_cast<int>(std::lround(c_.settings->get("audio.out.afsSend", 0))),
                                    static_cast<int>(std::lround(c_.settings->get("audio.in.afsReturn", 0))));
    }

private:
    int scene() const
    {
        const auto* st = c_.state();
        return st != nullptr ? (st->scene - 1) & (base::kScenes - 1) : c_.bus->project().settings.currentScene;
    }
    AppContext& c_;
    engine::fxbank::AnalogFilterControls control_ {};
    std::map<std::string, float, std::less<>> memory_;
};

constexpr std::uint64_t kSettleBlocks = 32; // lint-ok: a posted switch is in the engine's feed well before this

struct FrameState
{
    explicit FrameState(AppContext& c) : ctx(c), afs(c) { sceneManager.scenes = slots; }
    AppContext& ctx;

    arr::RowClipboard rows;
    std::vector<gui::screens::ArrangerRow> arrangerRows;
    gui::screens::ArrangerView arranger;

    sc::Clipboard clip;
    std::uint64_t clipGeneration = 0;
    std::array<gui::screens::SceneSlot, base::kScenes> slots {};
    int slotsSteps = base::kStepsPerPattern; // BAR MODE's longest pattern the slots were filled for
    gui::screens::SceneManagerView sceneManager;
    std::uint64_t seenBlocks = 0;
    int requestedScene = -1, requestedPattern = -1; // a switch posted to the engine, not yet seen in its feed
    std::uint64_t requestedAt = 0;                  // ... the engine's block counter then
    bool requestedTempo = false;                    // ... which takes the scene's tempo (SCENE BPM ASK answered USE)
    // SCENE BPM ASK's open question: the popup owns it, so it is gone when the popup is.
    struct Question
    {
        gui::PopupWidget* popup = nullptr;
        bool answered = false;
    };
    std::weak_ptr<Question> question;
    edit::Subscription opened;
    std::uint64_t openedGeneration = 0; // the project opened_() last saw

    gui::screens::MixerView mixer;
    int busPage = 0;
    gui::screens::BpmQuantizeView bpm;
    std::unique_ptr<domain::InputBpm> inputBpm; // AUDIO INPUT BPM: made on the panel's first read
    double nowMs = 0;                           // the last UI frame's time
    bool liveQuantPosted = false;               // ControlId::LiveQuant sent to this engine
    std::uint64_t liveQuantBlocks = 0;          // its last block counter (a restart posts again)
    int liveQuantGrid = -1;                     // the grid index last posted
    AfsValues afs;

    const model::Project& project() const { return ctx.bus->project(); }
    bool run(std::unique_ptr<edit::Command> c) { return ctx.bus->execute(std::move(c)); } // false: none, or refused
    // A copy or undo needs the sound heard now. Keep the original when it cannot be captured.
    bool capture(int scene, std::optional<int> track = {}) const
    {
        if (ctx.plugins == nullptr || scene < 0 || scene >= base::kScenes)
            return true;
        if (auto saved = ctx.plugins->saveForEdit({.scene = scene, .track = track}); ! saved)
        {
            if (ctx.host != nullptr)
                ctx.host->showToast(saved.error().message);
            return false;
        }
        return true;
    }
    // The current scene / pattern (0-based): the UI's (which follows the engine), else the model's.
    std::pair<int, int> current() const
    {
        if (const auto* st = ctx.state())
            return {(st->scene - 1) & (base::kScenes - 1), (st->pattern - 1) & (base::kPatterns - 1)};
        return {project().settings.currentScene, project().settings.currentPattern};
    }
    bool playing() const { return ctx.engine != nullptr && ctx.engine->playing(); }
    bool songMode() const { return project().settings.playArrangement && arr::rowCount(project()) > 0; }

    // ---- scene / pattern switch
    bool appliesSceneTempo() const { return sceneBpmPolicy(ctx.settings) == SceneBpmPolicy::Apply; }
    bool queue(int scene, int pattern)
    {
        if (songMode())
            return false;
        return ask(scene, pattern) || request(scene, pattern, appliesSceneTempo());
    }
    // SCENE BPM ASK: a switch by hand to another scene whose own tempo differs from the current one waits for the
    // answer (true). USE takes the scene's tempo with the switch, KEEP only switches, CANCEL and BACK stay here.
    bool ask(int scene, int pattern)
    {
        if (const auto open = question.lock(); open && ! open->answered && open->popup != nullptr)
            open->popup->cancel(); // another scene chosen meanwhile
        scene &= base::kScenes - 1;
        if (songMode() || ctx.host == nullptr || sceneBpmPolicy(ctx.settings) != SceneBpmPolicy::Ask ||
            scene == project().settings.currentScene)
            return false;
        const auto& own = project().scenes[at(scene)].bpm;
        const double tempo = project().settings.tempo;
        if (! own || std::abs(*own - tempo) < 0.05)
            return false;
        char line[64], now[64], keep[24], use[24];
        std::snprintf(line, sizeof line, "Scene %d has its own tempo: %.1f BPM.", scene + 1, *own);
        std::snprintf(now, sizeof now, "The current tempo is %.1f BPM.", tempo);
        std::snprintf(keep, sizeof keep, "KEEP %.1f", tempo);
        std::snprintf(use, sizeof use, "USE %.1f", *own);
        auto q = std::make_shared<Question>();
        gui::MessageRequest r;
        r.title = "SCENE BPM";
        r.lines = {line, now};
        r.buttons = {{"CANCEL", gui::ButtonStyle::Plain},
                     {keep, gui::ButtonStyle::Plain},
                     {use, gui::ButtonStyle::Primary}};
        r.onResult = [this, q, scene, pattern, generation = ctx.bus->generation()](int button) {
            q->answered = true;
            if (button > 0 && ! songMode() && ctx.bus->generation() == generation) // not in another project
                request(scene, pattern, button == 2);
        };
        q->popup = ctx.host->showPopup(std::make_unique<gui::Message>(std::move(r)));
        question = q;
        return q->popup != nullptr;
    }
    bool request(int scene, int pattern, bool sceneTempo)
    {
        scene &= base::kScenes - 1;
        pattern &= base::kPatterns - 1;
        if (ctx.engine != nullptr)
        {
            SwitchMsg m;
            m.op = SwitchOp::Request;
            m.scene = static_cast<std::uint8_t>(scene);
            m.pattern = static_cast<std::uint8_t>(pattern);
            m.flag = sceneTempo;
            if (! ctx.engine->bridge().post(m))
                return false;
            requestedAt = ctx.engine->feed().blocks;
            requestedScene = scene;
            requestedPattern = pattern;
            requestedTempo = sceneTempo;
            if (playing())
                return true; // the engine switches at the boundary; follow() takes it into the model
        }
        run(sc::setCurrent(project(), scene, pattern, sceneTempo)); // stopped: at once (SCN-021)
        return true;
    }
    // Once per frame: the model's selection follows the switches the engine made (queued ones, the arranger's).
    void follow()
    {
        // Another project was opened and the change is not delivered yet: the engine still stands where the last one was.
        if (ctx.engine == nullptr || ctx.bus->generation() != openedGeneration)
            return;
        const auto feed = ctx.engine->feed();
        if (feed.blocks == seenBlocks)
            return; // the engine is not running: nothing new
        seenBlocks = feed.blocks;
        bool sceneTempo = appliesSceneTempo() && ! songMode(); // a song plays at its rows' tempo
        if (requestedScene >= 0)
        {
            if (! songMode() && (feed.scene != requestedScene || feed.pattern != requestedPattern))
            {
                const bool queued = feed.pendingScene == requestedScene && feed.pendingPattern == requestedPattern;
                if (queued || feed.blocks - requestedAt < kSettleBlocks)
                    return; // still on its way (else a key replaced or cancelled it)
            }
            else if (requestedTempo && ! songMode())
                sceneTempo = true;
            requestedScene = requestedPattern = -1;
            requestedTempo = false;
        }
        run(sc::setCurrent(project(), feed.scene, feed.pattern, sceneTempo));
    }
    // A project was opened: the engine starts from its saved selection.
    void opened_(const edit::ChangeSet& changes)
    {
        if (changes.touches(edit::Structure::Project))
        {
            if (ctx.engine != nullptr)
                ctx.engine->engine().setCueSelection({});
            openedGeneration = ctx.bus->generation();
            requestedScene = requestedPattern = -1; // a switch still on its way was the last project's
            requestedTempo = false;
            selectSaved();
        }
    }

    sc::Clipboard& clipboard()
    {
        const auto generation = ctx.bus->generation();
        if (clipGeneration != generation)
        {
            clip.clear();
            sceneManager.clipboard = {};
            ++sceneManager.copyNumber;
            clipGeneration = generation;
        }
        return clip;
    }

    // LIVE QNT: the engine's grid is the QUANTIZE row's index (0 OFF … 5 1/8), the same the panel shows; posted
    // when it changes or the engine (re)starts (its block counter went back or stopped). The switch itself is the
    // catalogue parameter project.liveQuantize (ParamApply).
    void postLiveQuant()
    {
        if (ctx.engine == nullptr)
            return;
        const int grid = domain::frame::recordQuantizeIndex(project().settings.padQuantize);
        const std::uint64_t blocks = ctx.engine->blocks();
        if (liveQuantPosted && blocks >= liveQuantBlocks && grid == liveQuantGrid)
        {
            liveQuantBlocks = blocks;
            return;
        }
        liveQuantPosted = true;
        liveQuantBlocks = blocks;
        liveQuantGrid = grid;
        ctx.engine->bridge().control(engine::bridge::ControlId::LiveQuant, static_cast<float>(grid),
                                     project().settings.liveQuantize);
    }

    void selectSaved()
    {
        if (ctx.engine == nullptr || playing() || songMode())
            return;
        const auto& s = project().settings;
        SwitchMsg m;
        m.op = SwitchOp::Restore;
        m.scene = static_cast<std::uint8_t>(s.currentScene & (base::kScenes - 1));
        m.pattern = static_cast<std::uint8_t>(s.currentPattern & (base::kPatterns - 1));
        if (ctx.engine->bridge().post(m))
        {
            requestedScene = m.scene;
            requestedPattern = m.pattern;
            requestedTempo = false;
            requestedAt = ctx.engine->feed().blocks;
        }
    }

    // ---- views
    const gui::screens::ArrangerView* arrangerView()
    {
        const auto& p = project();
        const int n = arr::rowCount(p);
        arrangerRows.resize(at(n));
        for (int r = 0; r < n; ++r)
        {
            const auto& s = p.arrangement.sections[at(r)];
            auto& row = arrangerRows[at(r)];
            row.scene = s.scene & (base::kScenes - 1);
            row.pattern = s.pattern & (base::kPatterns - 1);
            row.repeats = s.repeats;
            row.bpm = s.bpm ? static_cast<float>(*s.bpm) : 0.0f;
            row.length16 = arr::length16(p, s, maxPatternSteps(ctx.settings));
        }
        arranger.rows = arrangerRows;
        arranger.playing = -1;
        arranger.remaining = 0;
        if (ctx.engine != nullptr && p.settings.playArrangement)
        {
            const auto feed = ctx.engine->feed();
            arranger.remaining = feed.arrangerRemaining;
            arranger.repeats = feed.arrangerRepeats;
            if (feed.arrangerRow < n)
                arranger.playing = feed.arrangerRow;
        }
        arranger.clipboardHasRow = rows.hasRow();
        arranger.changes = ctx.bus->changes();
        return &arranger;
    }

    static gui::screens::FollowRuleView followView(const model::FollowRule& r) noexcept // FOLLOW ACTIONS
    {
        return {static_cast<std::uint8_t>(r.action), r.count, r.chance, r.target, r.bars};
    }

    // `maxSteps`: BAR MODE's longest pattern (model/BarMode.h): the steps past it count as stored, not played.
    static void refreshPattern(gui::screens::ScenePattern& view, const model::Pattern& pattern, int maxSteps)
    {
        constexpr int wordSteps = std::numeric_limits<std::uint32_t>::digits;
        const int length = std::clamp(pattern.length, 0, maxSteps);
        view.length = model::playedSteps(pattern.length, maxSteps);
        view.follow = followView(pattern.follow);
        view.hasStoredSteps.reset();
        view.tracksWithTriggers = 0;
        bool hasActiveSteps = false;
        for (int t = 0; t < base::kTracks; ++t)
        {
            view.trackFollow[at(t)] = followView(pattern.trackFollow[at(t)]);
            base::StepMask bits;
            const auto& cells = pattern.cells[at(t)];
            // Pack one word at a time to avoid writing to the bitset for each cell.
            for (int first = 0; first < length; first += wordSteps)
            {
                std::uint32_t word = 0;
                const int count = std::min(wordSteps, length - first);
                for (int bit = 0; bit < count; ++bit)
                {
                    const auto trig = cells[at(first + bit)].trig;
                    const bool trigger = trig == model::Trig::Full || trig == model::Trig::Half;
                    word |= static_cast<std::uint32_t>(trigger) << bit;
                    hasActiveSteps |= trig != model::Trig::Off;
                }
                if (word != 0)
                    bits |= base::StepMask {word} << first;
            }
            view.triggers[at(t)] = bits;
            if (bits.any())
                view.tracksWithTriggers |= static_cast<std::uint16_t>(1u << t);
        }
        view.hasContent = view.tracksWithTriggers != 0;
        if (hasActiveSteps)
            view.hasStoredSteps = true;
    }

    static bool hasStoredSteps(gui::screens::ScenePattern& view, const model::Pattern& pattern, int maxSteps)
    {
        if (! view.hasStoredSteps.has_value())
        {
            const int length = std::clamp(pattern.length, 0, maxSteps);
            view.hasStoredSteps = std::any_of(pattern.cells.begin(), pattern.cells.end(), [length](const auto& cells) {
                return std::any_of(cells.begin() + length, cells.end(),
                                   [](const model::StepCell& cell) { return ! cell.empty(); });
            });
        }
        return *view.hasStoredSteps;
    }

    const gui::screens::SceneManagerView* sceneManagerView()
    {
        clipboard();
        const auto& p = project();
        const auto& revisions = ctx.bus->sceneRevisions();
        bool refreshed = false;
        if (const int steps = maxPatternSteps(ctx.settings); steps != slotsSteps) // BAR MODE changed: fill them again
        {
            slotsSteps = steps;
            for (auto& slot : slots)
            {
                slot.revision = ~std::uint64_t {};
                for (auto& pattern : slot.patterns)
                    pattern = {};
            }
        }
        for (int s = 0; s < base::kScenes; ++s)
        {
            auto& slot = slots[at(s)];
            const auto& revision = revisions[at(s)];
            if (slot.revision == revision.scene)
                continue;
            slot.revision = revision.scene;
            refreshed = true;
            const auto& scene = p.scenes[at(s)];
            slot.name = scene.name;
            slot.follow = followView(scene.follow);
            slot.loadedTracks = slot.loopingTracks = slot.tracksWithTriggers = 0;
            for (int t = 0; t < base::kTracks; ++t)
            {
                const auto& track = scene.tracks[at(t)];
                if (track.type == model::TrackType::Deck      ? ! track.deck.song.empty()
                    : track.type != model::TrackType::Sample || ! track.playback.sample.empty())
                    slot.loadedTracks |= static_cast<std::uint16_t>(1u << t);
                if (track.type == model::TrackType::Sample && track.playback.loop)
                    slot.loopingTracks |= static_cast<std::uint16_t>(1u << t);
                slot.trackColours[at(t)] = track.colour;
            }
            slot.hasContent = ! slot.name.empty() || slot.loadedTracks != 0;
            for (int pat = 0; pat < base::kPatterns; ++pat)
            {
                auto& dst = slot.patterns[at(pat)];
                const auto& pattern = scene.patterns[at(pat)];
                const auto patternRevision = revision.pattern(at(pat));
                if (dst.revision != patternRevision)
                {
                    refreshPattern(dst, pattern, slotsSteps);
                    dst.revision = patternRevision;
                }
                slot.hasContent = slot.hasContent || hasStoredSteps(dst, pattern, slotsSteps);
                slot.tracksWithTriggers |= dst.tracksWithTriggers;
            }
        }
        if (refreshed)
            ++sceneManager.revision;
        sceneManager.pendingScene = sceneManager.pendingPattern = -1;
        sceneManager.playScene = sceneManager.playPattern = sceneManager.playStep = -1;
        sceneManager.queueHandled = ctx.engine != nullptr;
        if (ctx.engine != nullptr)
        {
            const auto feed = ctx.engine->feed();
            sceneManager.pendingScene = feed.pendingScene;
            sceneManager.pendingPattern = feed.pendingPattern;
            sceneManager.playScene = feed.scene;
            sceneManager.playPattern = feed.pattern;
            // Paused or stopped: the header's position. Before the first step is heard (a count-in, the output's
            // latency): step 1.
            const int length = p.scenes[at(feed.scene)].patterns[at(feed.pattern)].length;
            sceneManager.playStep =
                feed.playing ? std::max(0, heardPatternStep(feed, length)) : static_cast<int>(feed.patternStep);
        }
        return &sceneManager;
    }

    const gui::screens::MixerView* mixerView()
    {
        const auto& scene = project().scenes[at(current().first)];
        // Each bus chain by the device that runs first, wherever it sits, and how many it holds (DEVICE CHAIN's SEND
        // and MASTER places).
        const auto chain = [this](const auto& order, std::string_view& name, int& devices) {
            name = "NONE";
            devices = 0;
            for (const auto slot : order)
                if (const auto type = domain::fxSlotOf(project(), static_cast<int>(slot), current().first, 0).type;
                    type != model::EffectType::Off && devices++ == 0)
                    name = domain::frame::effectName(type);
        };
        chain(base::inOrder(base::kSendFxSlots, scene.sendOrder), mixer.sendFx, mixer.sendDevices);
        chain(base::inOrder(base::kMasterFxSlots, scene.masterOrder), mixer.masterFx, mixer.masterDevices);
        mixer.busPage = busPage;
        mixer.cue = ctx.engine != nullptr ? ctx.engine->engine().cueSelection() : base::CueSelection{};
        return &mixer;
    }

    const gui::screens::BpmQuantizeView* bpmView()
    {
        bpm.recordQuantize = domain::frame::recordQuantizeIndex(project().settings.padQuantize);
        bpm.liveQuantize = project().settings.liveQuantize;
        if (! inputBpm)
            inputBpm = std::make_unique<domain::InputBpm>(ctx.engine != nullptr ? &ctx.engine->engine() : nullptr);
        inputBpm->poll(nowMs);
        const auto reading = inputBpm->reading();
        bpm.audioValid = reading.valid;
        bpm.audioBpm = static_cast<float>(reading.bpm);
        bpm.audioSync = ctx.midi != nullptr && ctx.midi->audioSync().running();
        if (bpm.audioSync)
        {
            const auto st = ctx.midi->audioSync().status();
            bpm.syncState = static_cast<int>(st.state);
            bpm.syncBpm = st.bpm;
            bpm.barMarked = st.bar;
        }
        return &bpm;
    }
};

void registerArranger(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView("arranger", [s] { return static_cast<const void*>(s->arrangerView()); });
    r.addCommand("arranger.insertCurrent", [s](const UiCommand& c) {
        const auto [scene, pattern] = s->current();
        return s->run(arr::insertRow(s->project(), c.a, arr::rowOf(scene, pattern)));
    });
    r.addCommand("arranger.move", [s](const UiCommand& c) { return s->run(arr::moveRow(s->project(), c.a, c.b)); });
    r.addCommand("arranger.duplicate", [s](const UiCommand& c) { return s->run(arr::duplicateRow(s->project(), c.a)); });
    r.addCommand("arranger.copy", [s](const UiCommand& c) {
        if (! s->rows.copy(s->project(), c.a))
            return false;
        ++s->arranger.copyNumber;
        return true;
    });
    r.addCommand("arranger.overwrite", [s](const UiCommand& c) { return s->run(s->rows.pasteOver(s->project(), c.a)); });
    r.addCommand("arranger.paste", [s](const UiCommand& c) { return s->run(s->rows.pasteBefore(s->project(), c.a)); });
    r.addCommand("arranger.delete", [s](const UiCommand& c) { return s->run(arr::deleteRow(s->project(), c.a)); });
    r.addCommand("arranger.clear", [s](const UiCommand&) { return s->run(arr::clear(s->project())); });
    const auto value = [](int field, int v) { return field == static_cast<int>(arr::RowField::Bpm) ? v / 10.0 : v; };
    r.addCommand("arranger.edit", [s, value](const UiCommand& c) {
        if (c.b < 0 || c.b > static_cast<int>(arr::RowField::Bpm))
            return false;
        return s->run(arr::editField(s->project(), c.a, static_cast<arr::RowField>(c.b), value(c.b, c.c)));
    });
    r.addCommand("arranger.append", [s, value](const UiCommand& c) {
        if (c.a < 0 || c.a > static_cast<int>(arr::RowField::Bpm))
            return false;
        const auto [scene, pattern] = s->current();
        const auto row = arr::withField(arr::rowOf(scene, pattern), static_cast<arr::RowField>(c.a), value(c.a, c.b));
        return s->run(arr::appendRow(s->project(), row));
    });
    r.addCommand("arranger.start", [s](const UiCommand& c) {
        if (s->ctx.engine == nullptr || c.a < 0 || c.a >= arr::rowCount(s->project()))
            return false;
        SwitchMsg m;
        m.op = SwitchOp::ArrangerStart;
        m.value = static_cast<float>(c.a);
        m.flag = true; // The panel shortcut starts playback as well as selecting the row.
        return s->ctx.engine->bridge().post(m);
    });
    const auto runEditHistory = [s](bool undo, bool toastFeedback) -> bool {
        auto* bus = s->ctx.bus;
        if (bus == nullptr)
            return false;
        const bool wantToast = toastFeedback && s->ctx.host != nullptr;
        const bool hadEntry = wantToast && (undo ? bus->canUndo() : bus->canRedo());
        std::string label;
        if (wantToast)
            label.assign(undo ? bus->undoLabel() : bus->redoLabel());
        const bool ok = ! bus->inGroup() && (undo ? bus->undo() : bus->redo());
        if (wantToast)
        {
            if (ok)
                s->ctx.host->showToast(label.empty() ? std::string(undo ? "UNDO" : "REDO")
                                                     : std::string(undo ? "UNDO: " : "REDO: ") + label);
            else if (! hadEntry)
                s->ctx.host->showToast(undo ? "NOTHING TO UNDO" : "NOTHING TO REDO");
            else if (bus->inGroup())
                s->ctx.host->showToast(undo ? "UNDO UNAVAILABLE" : "REDO UNAVAILABLE");
            // Refused: whoever keeps what the step would replace has said why.
        }
        return ok;
    };
    r.addCommand("edit.undo", [runEditHistory](const UiCommand& c) { return runEditHistory(true, c.a != 0); });
    r.addCommand("edit.redo", [runEditHistory](const UiCommand& c) { return runEditHistory(false, c.a != 0); });
}

void registerSceneManager(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    s->sceneManager.occupied = [w = std::weak_ptr<FrameState>(s)](int scene, int pattern) {
        const auto st = w.lock();
        if (! st || scene < 0 || scene >= base::kScenes || pattern >= base::kPatterns)
            return true;
        const auto& dst = st->project().scenes[at(scene)];
        if (pattern < 0)
            return dst != sc::defaultScene(scene);
        // A dark pattern key may still have locks, hidden steps, motion, a frozen take or other edits.
        if (dst.patterns[at(pattern)] != model::Pattern {})
            return true;
        for (const auto& track : dst.tracks)
        {
            if (track.isFrozen() && (track.plugin.frozen->start[at(pattern)] || track.plugin.frozen->length[at(pattern)]))
                return true;
            for (const auto& lane : track.motion)
                if (lane.pattern == pattern)
                    return true;
        }
        return false;
    };
    s->sceneManager.setName = [w = std::weak_ptr<FrameState>(s)](int scene, std::string_view name) {
        if (auto st = w.lock())
            st->run(sc::renameScene(st->project(), scene, name));
    };
    r.addView("sceneManager", [s] { return static_cast<const void*>(s->sceneManagerView()); });
    r.addFrame([s](double now) {
        s->nowMs = now;
        if (s->inputBpm)
            s->inputBpm->idle(now); // the panel closed: the tap goes off
        s->follow();
    });
    s->openedGeneration = s->ctx.bus->generation();
    s->selectSaved(); // the project opened before the GUI (resume)
    s->opened = s->ctx.bus->subscribe([w = std::weak_ptr<FrameState>(s)](const edit::ChangeSet& c) {
        if (auto st = w.lock())
            st->opened_(c);
    });

    const auto sceneOf = [](int at) { return (at / base::kPatterns) & (base::kScenes - 1); };
    const auto patternOf = [](int at) { return at & (base::kPatterns - 1); };
    r.addCommand("scene.queue", [s](const UiCommand& c) { return s->queue(c.a, c.b); });
    r.addCommand("scene.ask", [s](const UiCommand& c) { return s->ask(c.a, c.b); }); // the step keys': true = it asks
    using Kind = gui::screens::SceneClipboard::Kind;
    r.addCommand("scene.copy", [s](const UiCommand& c) {
        if (! s->capture(c.a) || ! s->clipboard().copyScene(s->project(), c.a))
            return false;
        ++s->sceneManager.copyNumber;
        s->sceneManager.clipboard = {Kind::Scene, c.a};
        return true;
    });
    r.addCommand("scene.paste", [s](const UiCommand& c) {
        return s->capture(c.a) && s->run(s->clipboard().pasteScene(s->project(), c.a));
    });
    r.addCommand("scene.copyTo", [s](const UiCommand& c) {
        return s->capture(c.a) && s->capture(c.b) && s->run(sc::copySceneTo(s->project(), c.a, c.b));
    });
    r.addCommand("scene.swap", [s](const UiCommand& c) {
        return s->capture(c.a) && s->capture(c.b) && s->run(sc::swapScenes(s->project(), c.a, c.b));
    });
    r.addCommand("scene.delete", [s](const UiCommand& c) {
        return s->capture(c.a) && s->run(sc::resetScene(s->project(), c.a));
    });
    r.addCommand("pattern.copy", [s](const UiCommand& c) {
        if (! s->clipboard().copyPattern(s->project(), c.a, c.b))
            return false;
        ++s->sceneManager.copyNumber;
        s->sceneManager.clipboard = {Kind::Pattern, c.a, c.b};
        return true;
    });
    r.addCommand("pattern.paste", [s](const UiCommand& c) { return s->run(s->clipboard().pastePattern(s->project(), c.a, c.b)); });
    r.addCommand("pattern.swap", [=](const UiCommand& c) {
        return s->run(sc::swapPatterns(s->project(), sceneOf(c.a), patternOf(c.a), sceneOf(c.b), patternOf(c.b)));
    });
    r.addCommand("pattern.delete", [s](const UiCommand& c) { return s->run(sc::resetPattern(s->project(), c.a, c.b)); });
    constexpr int kByte = 8, kByteMask = 0xFF; // lint-ok: c packs first step << 8 | count
    r.addCommand("steps.copy", [=](const UiCommand& c) {
        const int scene = sceneOf(c.a), pattern = patternOf(c.a);
        const int first = (c.c >> kByte) & kByteMask, count = c.c & kByteMask;
        if (! s->clipboard().copySteps(s->project(), scene, pattern, c.b, first, count))
            return false;
        ++s->sceneManager.copyNumber;
        s->sceneManager.clipboard = {Kind::Sequence, scene, pattern, c.b, first, count};
        return true;
    });
    r.addCommand("steps.paste", [=](const UiCommand& c) {
        return s->run(s->clipboard().pasteSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, c.c,
                                                maxPatternSteps(s->ctx.settings)));
    });
    r.addCommand("steps.delete", [=](const UiCommand& c) {
        return s->run(sc::clearSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, (c.c >> kByte) & kByteMask,
                                     c.c & kByteMask));
    });
    r.addCommand("track.copy", [s](const UiCommand& c) {
        if (! s->capture(c.a, c.b) || ! s->clipboard().copyTrack(s->project(), c.a, c.b, c.c != 0))
            return false;
        ++s->sceneManager.copyNumber;
        s->sceneManager.clipboard = {Kind::Track, c.a, 0, c.b};
        return true;
    });
    r.addCommand("track.paste", [s](const UiCommand& c) {
        return s->capture(c.a, c.b) && s->run(s->clipboard().pasteTrack(s->project(), c.a, c.b, c.c != 0));
    });
    r.addCommand("track.exchange", [s](const UiCommand& c) { // TRACK SETTING: a = scene, b / c = the tracks
        return s->capture(c.a, c.b) && s->capture(c.a, c.c) && s->run(sc::exchangeTracks(s->project(), c.a, c.b, c.c));
    });
    r.addCommand("track.delete", [s](const UiCommand& c) {
        return s->capture(c.a, c.b) && s->run(sc::resetTrack(s->project(), c.a, c.b, c.c != 0));
    });
    r.addCommand("follow.set", [=](const UiCommand& c) { // FOLLOW ACTIONS: c = field << 8 | value
        const int field = (c.c >> kByte) & kByteMask;
        if (field > static_cast<int>(sc::FollowField::Unit))
            return false;
        return s->run(sc::setFollow(s->project(), sceneOf(c.a), patternOf(c.a), c.b,
                                    static_cast<sc::FollowField>(field), c.c & kByteMask));
    });
}

void registerMixerAndTransport(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView("mixer", [s] { return static_cast<const void*>(s->mixerView()); });
    r.addCommand("mixer.setCue", [s](const UiCommand& c) {
        if (s->ctx.engine == nullptr || c.a < 0 || c.a > std::numeric_limits<std::uint16_t>::max() ||
            c.b < 0 || c.b > static_cast<int>(base::CueInput::Stereo))
            return false;
        s->ctx.engine->engine().setCueSelection({static_cast<std::uint16_t>(c.a), static_cast<base::CueInput>(c.b)});
        return true;
    });
    r.addCommand("mixer.busPage", [s](const UiCommand& c) {
        s->busPage = c.a != 0 ? 1 : 0;
        return true;
    });
    r.addValues("afs.", &s->afs);
    r.addCommand("afs.toggleActive", [s](const UiCommand&) {
        s->afs.toggleActive();
        return true;
    });
    r.addFrame([s](double) { s->afs.frame(); });

    r.addView("bpmQuantize", [s] { return static_cast<const void*>(s->bpmView()); });
    r.addCommand("seq.recordQuantize", [s](const UiCommand& c) {
        if (c.a < 0 || c.a >= domain::frame::kRecordQuantizeCount)
            return false;
        const auto unit = domain::frame::recordQuantizeUnit(c.a);
        if (s->project().settings.padQuantize != unit)
            s->ctx.bus->execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPadQuantize,
                                                                 base::Scope::project(), static_cast<double>(unit)));
        s->postLiveQuant(); // the grid follows the QUANTIZE row (and a grid chosen anew is posted)
        return true;
    });
    r.addCommand("seq.liveQuantize", [s](const UiCommand& c) {
        const bool on = c.a != 0;
        if (s->project().settings.liveQuantize != on)
            s->ctx.bus->execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectLiveQuantize,
                                                                 base::Scope::project(), on ? 1.0 : 0.0));
        s->postLiveQuant();
        return true;
    });
    r.addFrame([s](double) { s->postLiveQuant(); });
    r.addCommand("transport.metronome", [s](const UiCommand& c) {
        s->bpm.metronome = c.a != 0;
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Metronome, 0.0f, s->bpm.metronome);
        return true;
    });
    r.addCommand("sync.beatOne", [s](const UiCommand&) { // AUDIO IN sync: the beat heard now is beat 1
        if (s->ctx.midi == nullptr || ! s->ctx.midi->audioSync().running())
            return false;
        s->ctx.midi->audioSync().markDownbeat();
        return true;
    });
    r.addCommand("transport.nudge", [s](const UiCommand& c) {
        if (s->ctx.engine == nullptr)
            return false;
        return s->ctx.engine->bridge().control(engine::bridge::ControlId::Nudge,
                                               static_cast<float>(std::clamp(c.a, -1, 1)));
    });
}
} // namespace

namespace
{
// The screens that take the touch strip from the ribbon while their STRIP is on, in the engine's order
// (EngineBridge, ControlId::RibbonStrip): the first one on has it. `also`: a second switch it needs (XFADER ON).
struct StripTaker
{
    std::string_view label, key, also;
};
constexpr StripTaker kStripTakers[] = {{"XFADER", "xf.strip", "xf.enabled"}, {"XY FX", "xy.strip", {}}};
static_assert(std::size(kStripTakers) + 1 <= gui::TouchStripView::kMaxOwners); // … and a deck

// View "touchStrip": the takers whose STRIP is on (the status row's STRIP chips).
void registerTouchStrip(UiRouter& router, const AppContext& context)
{
    auto view = std::make_shared<gui::TouchStripView>();
    router.addView(gui::kTouchStripView,
                   [view, &router, decks = context.decks]
                   {
                       auto& values = router.values();
                       const auto on = [&values](std::string_view key)
                       { return key.empty() || (values.spec(key) != nullptr && values.get(key, 0) >= 0.5f); };
                       view->count = 0;
                       if (decks != nullptr && decks->stripPlace() >= 0) // before the engine hears of it
                           view->owners[static_cast<std::size_t>(view->count++)] = "DECK";
                       for (const auto& t : kStripTakers)
                           if (values.spec(t.key) != nullptr && on(t.key) && on(t.also))
                               view->owners[static_cast<std::size_t>(view->count++)] = t.label;
                       return static_cast<const void*>(view.get());
                   });
}
} // namespace

void registerFrameArea(UiRouter& router, AppContext& context)
{
    if (context.bus == nullptr)
        return;
    auto state = std::make_shared<FrameState>(context);
    registerArranger(router, state);
    registerSceneManager(router, state);
    registerMixerAndTransport(router, state);
    frame::registerProjectViews(router, context);
    frame::registerRenderViews(router, context);
    frame::registerXyFxViews(router, context);
    registerTouchStrip(router, context);
    frame::registerXfaderViews(router, context);
    frame::registerMasterMeterViews(router, context);
    frame::registerScopeViews(router, context);
    frame::registerHistoryViews(router, context);
}
} // namespace app
