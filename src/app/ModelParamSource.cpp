#include "app/ModelParamSource.h"
#include "domain/NoteSteps.h"

#include "base/Log.h"
#include "domain/ExternalMidi.h"
#include "domain/FrameOps.h"
#include "domain/MuteMemory.h"
#include "domain/PluginState.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "gui/core/Columns.h"
#include "model/LockEnds.h"
#include "model/PluginMotion.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <vector>

namespace app
{
namespace
{
base::Scope scopeOf(const params::ParamSpec& p, std::uint16_t gui) noexcept
{
    const base::SceneIndex scene {(gui >> 4) & (base::kScenes - 1)};
    switch (p.scope)
    {
    case params::ParamScope::Project:
        return base::Scope::project();
    case params::ParamScope::Scene:
        return base::Scope::ofScene(scene);
    case params::ParamScope::Track:
        break;
    }
    return base::Scope::ofTrack(scene, base::TrackIndex {gui & (base::kTracks - 1)});
}

// The track `s` names, if it is an EXTERNAL MIDI track.
const model::Track* externalMidiTrack(const model::Project& p, base::Scope s) noexcept
{
    if (! s.isTrack())
        return nullptr;
    const auto& t = p.scenes[static_cast<std::size_t>(s.scene.value())].tracks[static_cast<std::size_t>(s.track.value())];
    return model::isExternalMidi(t.type) ? &t : nullptr;
}

int model::PatternMidiProgram::* programMember(params::ParamId id) noexcept
{
    switch (id)
    {
    case params::ParamId::MidiBankMsb: return &model::PatternMidiProgram::bankMsb;
    case params::ParamId::MidiBankLsb: return &model::PatternMidiProgram::bankLsb;
    case params::ParamId::MidiProgram: return &model::PatternMidiProgram::program;
    default: return nullptr;
    }
}

base::PatternIndex programPattern(std::uint16_t scope, const int* selected) noexcept
{
    const int pinned = scope >> 8;
    return base::PatternIndex {pinned != 0 ? pinned - 1 : (selected != nullptr ? *selected : -1)};
}

template <typename Project>
auto& programAt(Project& project, base::Scope track, base::PatternIndex pattern) noexcept
{
    return project.scenes[static_cast<std::size_t>(track.scene.value())]
        .patterns[static_cast<std::size_t>(pattern.value())]
        .midiPrograms[static_cast<std::size_t>(track.track.value())];
}

edit::ExchangeSlot<model::PatternMidiProgram> programSlot(base::Scope track, base::PatternIndex pattern) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& c) noexcept -> model::PatternMidiProgram& {
                return programAt(p, c.scope, c.pattern);
            },
            {edit::Structure::PatternMidiProgram, track, pattern}};
}

// What an edit of a generator brings with it. One nobody has touched joins the kit's GROOVE. Any other keeps its sound,
// so switching off one that only plays its defaults marks it as used: it must come back as it was.
std::vector<domain::GenerateEdit> generateEdits(const model::Project& project, const params::ParamSpec& p,
                                                base::Scope s, double v)
{
    if (! s.isTrack() || ! std::string_view(p.key).starts_with("seq.gen."))
        return {};
    auto first = domain::firstGenerateEdits(project, s);
    if (p.id == params::ParamId::SeqGenKit && model::kit::melodic(static_cast<int>(v)))
        for (const auto& e : domain::melodyEdits(project, s))
            first.push_back(e);
    if (! first.empty())
        return first;
    auto g = project.scenes[static_cast<std::size_t>(s.scene.value())]
                 .tracks[static_cast<std::size_t>(s.track.value())]
                 .seq.gen;
    g.enabled = false;
    if (p.id == params::ParamId::SeqGenOn && v < 0.5 && g == model::GenerativeSettings{})
        return {{s, params::ParamId::SeqGenPhraseReact, 1}};
    return {};
}
// Joined to the edit that brought them, so one undo takes back the whole turn of the knob.
void addGenerateEdits(std::vector<std::unique_ptr<edit::Command>>& change,
                      const std::vector<domain::GenerateEdit>& edits, edit::Coalesce coalesce)
{
    for (const auto& e : edits)
        change.push_back(std::make_unique<edit::SetParam>(e.id, e.track, e.value, coalesce));
}
// What a track takes on as it joins the kit can include the setting that is being edited. The last value stands alone:
// a group that sets one thing twice cannot be joined to the group before it without losing what UNDO gives back.
std::vector<std::unique_ptr<edit::Command>> onePerSetting(std::vector<std::unique_ptr<edit::Command>> edits)
{
    std::vector<std::unique_ptr<edit::Command>> kept;
    kept.reserve(edits.size());
    for (auto& e : edits)
    {
        std::erase_if(kept, [&](const auto& earlier) { return earlier->absorbs(*e); });
        kept.push_back(std::move(e));
    }
    return kept;
}
std::unique_ptr<edit::Command> generateChange(const params::ParamSpec& p,
                                              std::vector<std::unique_ptr<edit::Command>> edits,
                                              edit::Coalesce coalesce, std::uint64_t gesture = 0)
{
    auto change = std::make_unique<edit::CommandGroup>(std::string(p.label), coalesce, gesture);
    for (auto& e : onePerSetting(std::move(edits)))
        change->add(std::move(e));
    return change;
}
// KIT STYLE and its beats belong to the whole kit, KEY and the chords to all of its notes.
bool isKitWide(params::ParamId id) noexcept
{
    return id == params::ParamId::SeqGenStyle || domain::isKitBeat(id) || domain::isKitTune(id);
}
} // namespace

const gui::ColumnSpec* ModelParamSource::spec(std::string_view key) const
{
    if (const auto* c = gui::columns::find(key))
        return c;
    return fallback_ != nullptr ? fallback_->spec(key) : nullptr;
}

float ModelParamSource::get(std::string_view key, std::uint16_t scope) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->get(key, scope) : 0.0f;
    if ((p->id == params::ParamId::TrackMute || p->id == params::ParamId::TrackSolo) && pattern_ != nullptr)
    {
        const auto s = scopeOf(*p, scope);
        const auto flag = p->id == params::ParamId::TrackMute ? domain::mutes::Flag::Mute : domain::mutes::Flag::Solo;
        return domain::mutes::on(bus_.project(), flag, s.scene.value(), *pattern_, s.track.value()) ? 1.0f : 0.0f;
    }
    const auto& project = bus_.project();
    if (p->id == params::ParamId::ProjectMasterVolume)
        return static_cast<float>(project.masterVolumeForScene(scope >> 4));
    const auto target = scopeOf(*p, scope);
    // The screens know one EXTERNAL MIDI type (domain/ExternalMidi.h), and AUDIO IN as it plays.
    if (const auto* t = externalMidiTrack(project, target))
    {
        if (p->id == params::ParamId::TrackType)
            return static_cast<float>(model::TrackType::Midi);
        if (p->id == params::ParamId::TrackSynthInput)
            return static_cast<float>(domain::externalMidi::audioIn(*t));
    }
    const auto v = params::get(project, p->id, target).value_or(p->defaultValue);
    if (p->id == params::ParamId::SeqGenRoll && v == 0.0)
        return static_cast<float>(params::get(project, params::ParamId::SeqGenBurst, target).value_or(0.0));
    if (project.midi.output.programPerPattern || (scope >> 8) != 0)
        if (const auto member = programMember(p->id))
            if (const auto pattern = programPattern(scope, pattern_); pattern.valid())
            {
                const auto& program = programAt(project, target, pattern);
                return static_cast<float>(model::PatternMidiProgram::resolve(program.*member, static_cast<int>(v)));
            }
    return static_cast<float>(v);
}

bool ModelParamSource::stockEnvelopeTiming(std::uint16_t scope) const noexcept
{
    const auto& project = bus_.project();
    return (project.settings.stockPlayback && ! project.settings.mode2000) || project.stockEnvelopeTiming(scope >> 4);
}

bool ModelParamSource::reset(std::string_view key, std::uint16_t scope)
{
    if (const auto* p = params::find(key))
    {
        set(key, scope, static_cast<float>(p->defaultValue));
        return true;
    }
    return fallback_ != nullptr && fallback_->reset(key, scope);
}

void ModelParamSource::set(std::string_view key, std::uint16_t scope, float value)
{
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ != nullptr)
            fallback_->set(key, scope, value);
        return;
    }
    const auto s = scopeOf(*p, scope);
    const double v = p->clamp(static_cast<double>(value));
    if ((p->id == params::ParamId::TrackMute || p->id == params::ParamId::TrackSolo) && pattern_ != nullptr)
    {
        // MUTE / SOLO MEMORY: to `v` as the track plays in the current pattern, in the layer the setting names.
        const auto flag = p->id == params::ParamId::TrackMute ? domain::mutes::Flag::Mute : domain::mutes::Flag::Solo;
        const auto memory = muteMemory ? muteMemory() : model::mutes::Memory::Scene;
        if (auto edit = domain::mutes::set(bus_.project(), memory, flag, s.scene.value(), *pattern_, s.track.value(),
                                           v >= 0.5))
            bus_.execute(std::move(edit));
        return;
    }
    const auto& project = bus_.project();
    if (p->id == params::ParamId::ProjectMasterVolume && project.settings.masterVolumePerScene)
    {
        const base::SceneIndex scene {(scope >> 4) & (base::kScenes - 1)};
        if (v != project.masterVolumeForScene(scene.value()))
            bus_.execute(std::make_unique<edit::SetParam>(params::ParamId::SceneMasterVolume,
                                                         base::Scope::ofScene(scene), v));
        return;
    }
    // Keep old projects sounding as saved up to the first edit of FUNKY ROLL.
    if (p->id == params::ParamId::SeqGenRoll &&
        params::get(project, params::ParamId::SeqGenBurst, s).value_or(0.0) > 0.0)
    {
        auto change = std::make_unique<edit::CommandGroup>("FUNKY ROLL");
        change->add(std::make_unique<edit::SetParam>(params::ParamId::SeqGenBurst, s, 0.0, edit::Coalesce::No));
        change->add(std::make_unique<edit::SetParam>(p->id, s, v, edit::Coalesce::No));
        bus_.execute(std::move(change));
        return;
    }
    const auto now = params::get(project, p->id, s);
    if (project.midi.output.programPerPattern || (scope >> 8) != 0)
        if (const auto member = programMember(p->id))
            if (const auto pattern = programPattern(scope, pattern_); pattern.valid())
            {
                const auto& prev = programAt(project, s, pattern);
                const bool picker = (scope >> 8) != 0;
                const int nextValue = picker && value == -1.0f ? -1 : static_cast<int>(v);
                const int currentValue = picker ? prev.*member : model::PatternMidiProgram::resolve(
                    prev.*member, static_cast<int>(now.value_or(p->defaultValue)));
                if (currentValue == nextValue)
                    return;
                model::PatternMidiProgram next = prev;
                next.*member = nextValue;
                bus_.execute(edit::makeSetValue(p->label, programSlot(s, pattern), next, edit::Coalesce::Yes,
                                                static_cast<std::uint64_t>(p->id)));
                return;
            }
    if (isKitWide(p->id) && s.isTrack())
        return setKit(*p, s, v);
    if (p->id == params::ParamId::SeqGenKit && s.isTrack())
        return setRole(*p, s, v);
    if (p->id == params::ParamId::TrackSynthInput && externalMidiTrack(project, s) != nullptr)
    {
        if (auto edit = domain::externalMidi::setAudioIn(project, s.scene.value(), s.track.value(), static_cast<int>(v)))
            bus_.execute(std::move(edit));
        return;
    }
    if (now && *now == v)
        return; // no command for no change (an encoder at its end stop)
    if (const auto edits = generateEdits(project, *p, s, v); ! edits.empty())
    {
        // GEN is a tap: a knob turned right after it stays an undo step of its own.
        const auto coalesce = p->id == params::ParamId::SeqGenOn ? edit::Coalesce::No : edit::Coalesce::Yes;
        std::vector<std::unique_ptr<edit::Command>> change;
        change.reserve(edits.size() + 1);
        addGenerateEdits(change, edits, coalesce);
        change.push_back(std::make_unique<edit::SetParam>(p->id, s, v, coalesce));
        bus_.execute(generateChange(*p, std::move(change), coalesce));
        return;
    }
    if (key == "track.type" && v == static_cast<double>(model::TrackType::Plugin) && trackTypeGuard_ &&
        ! trackTypeGuard_(s.scene.value(), s.track.value()))
        return;
    if (p->id == params::ParamId::ProjectMasterKey || p->id == params::ParamId::TrackMasterKeyFollow)
    {
        auto edit = p->id == params::ParamId::ProjectMasterKey
                        ? domain::frame::setMasterKey(bus_.project(), static_cast<int>(v))
                        : domain::frame::setMasterKeyFollow(bus_.project(), s, static_cast<int>(v));
        if (edit)
            bus_.execute(std::move(edit));
        return;
    }
    if (p->id == params::ParamId::MidiScaleType && static_cast<int>(v) == model::scales::kDrumMap)
        if (auto map = domain::plugins::chooseDrumMap(project, s.scene.value(), s.track.value()))
        {
            bus_.execute(std::move(map));
            return;
        }
    if (v >= 0.5 && (p->id == params::ParamId::ProjectMode2000 || p->id == params::ParamId::ProjectStockPlayback))
    {
        const auto other = p->id == params::ParamId::ProjectMode2000 ? params::ParamId::ProjectStockPlayback
                                                                  : params::ParamId::ProjectMode2000;
        if (params::get(bus_.project(), other, s).value_or(0.0) >= 0.5)
        {
            auto change = std::make_unique<edit::CommandGroup>("Sound Mode");
            change->add(std::make_unique<edit::SetParam>(other, s, 0.0, edit::Coalesce::No));
            change->add(std::make_unique<edit::SetParam>(p->id, s, v, edit::Coalesce::No));
            bus_.execute(std::move(change));
            return;
        }
    }
    if (motionGesture && s.isTrack())
        motionGesture(key, s, v);
    if (p->id == params::ParamId::TrackType && s.isTrack())
    {
        // A new TRACK TYPE drops the track's MOTION RECORD lanes in the scene (they hold the old type's parameters):
        // one undo step with the type, logged.
        int dropped = 0, devices = 0;
        auto change = domain::externalMidi::changeType(project, s.scene.value(), s.track.value(),
                                                       static_cast<model::TrackType>(static_cast<int>(v)), dropped,
                                                       &devices);
        if (dropped > 0)
            APP_LOG_INFO("motion", "TRACK TYPE change: %d motion lane(s) of track %d dropped", dropped,
                         s.track.value() + 1);
        if (change && bus_.execute(std::move(change)) && devices > 0 && devicesRemoved)
            devicesRemoved(devices);
        return;
    }
    if (p->id == params::ParamId::PlaybackLoop && s.isTrack() &&
        bus_.project().scenes[static_cast<std::size_t>(s.scene.value())]
                .tracks[static_cast<std::size_t>(s.track.value())]
                .type == model::TrackType::Sample)
    {
        // Use LOOP for the stock one-shot / loop defaults. A later manual velocity edit stays independent.
        auto change = std::make_unique<edit::CommandGroup>("LOOP");
        change->add(std::make_unique<edit::SetParam>(p->id, s, v, edit::Coalesce::No));
        change->add(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive, s, v >= 0.5 ? 0.0 : 1.0,
                                                     edit::Coalesce::No));
        bus_.execute(std::move(change));
        return;
    }
    bus_.execute(std::make_unique<edit::SetParam>(p->id, s, v));
}

// A turn of the knob is one undo step for the whole kit.
void ModelParamSource::setKit(const params::ParamSpec& p, base::Scope s, double v, std::uint64_t gesture)
{
    const auto& project = bus_.project();
    const int value = static_cast<int>(v);
    auto edits = p.id == params::ParamId::SeqGenStyle
                     ? domain::KitBeatEdits{{}, domain::kitStyleEdits(project, s, value)}
                 : domain::isKitTune(p.id)
                     ? domain::KitBeatEdits{{}, domain::kitTuneEdits(project, s, p.id, value)}
                     : domain::kitBeatEdits(project, s, p.id, value, generatePart && generatePart());
    auto& all = edits.first;
    all.insert(all.end(), edits.kit.begin(), edits.kit.end());
    if (all.empty())
        return; // an encoder at its end stop
    std::vector<std::unique_ptr<edit::Command>> change;
    change.reserve(all.size());
    addGenerateEdits(change, all, edit::Coalesce::Yes);
    bus_.execute(generateChange(p, std::move(change), edit::Coalesce::Yes, gesture));
}

// KIT ROLE. A turn from the drums into the parts that play notes brings the kit's harmony along, all in one undo step.
void ModelParamSource::setRole(const params::ParamSpec& p, base::Scope s, double v, std::uint64_t gesture)
{
    const auto& gen = bus_.project()
                          .scenes[static_cast<std::size_t>(s.scene.value())]
                          .tracks[static_cast<std::size_t>(s.track.value())]
                          .seq.gen;
    const int role = static_cast<int>(v);
    // A DRUM MACHINE keeps the role it had before. Choosing that part of notes once more takes the track back to it.
    if (gen.kitRole == role && ! (gen.drums && model::kit::melodic(role)))
        return;
    std::vector<std::unique_ptr<edit::Command>> change;
    addGenerateEdits(change, generateEdits(bus_.project(), p, s, v), edit::Coalesce::Yes);
    change.push_back(std::make_unique<edit::SetParam>(p.id, s, v, edit::Coalesce::Yes));
    bus_.execute(generateChange(p, std::move(change), edit::Coalesce::Yes, gesture));
}

void ModelParamSource::setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture)
{
    if (edits.empty())
        return;
    if (edits.size() == 1)
        if (const auto* p = params::find(edits.front().key);
            p != nullptr && (isKitWide(p->id) || p->id == params::ParamId::SeqGenKit))
            if (const auto s = scopeOf(*p, scope); s.isTrack())
            {
                const double v = p->clamp(static_cast<double>(edits.front().value));
                return isKitWide(p->id) ? setKit(*p, s, v, gesture) : setRole(*p, s, v, gesture);
            }
    bool anyCatalogue = false, anyFallback = false, special = false;
    const auto& project = bus_.project();
    std::array<const params::ParamSpec*, 8> specs {};
    const bool cached = edits.size() <= specs.size();
    for (std::size_t i = 0; i < edits.size(); ++i)
    {
        const auto* p = params::find(edits[i].key);
        if (cached)
            specs[i] = p;
        if (p == nullptr)
        {
            anyFallback = true;
            continue;
        }
        anyCatalogue = true;
        if (p->id == params::ParamId::TrackMute || p->id == params::ParamId::TrackSolo ||
            p->id == params::ParamId::TrackType || p->id == params::ParamId::TrackSynthInput ||
            p->id == params::ParamId::PlaybackLoop ||
            p->id == params::ParamId::ProjectMasterKey || p->id == params::ParamId::TrackMasterKeyFollow ||
            isKitWide(p->id) ||
            ((project.midi.output.programPerPattern || (scope >> 8) != 0) && programMember(p->id) != nullptr))
            special = true;
    }
    if (! anyCatalogue)
    {
        if (fallback_ != nullptr)
            fallback_->setParams(scope, edits, gesture);
        return;
    }
    if (anyFallback || special)
    {
        gui::ParamSource::setParams(scope, edits, gesture);
        return;
    }
    std::vector<std::unique_ptr<edit::Command>> cmds;
    for (std::size_t i = 0; i < edits.size(); ++i)
    {
        const auto& e = edits[i];
        const auto* p = cached ? specs[i] : params::find(e.key);
        const double v = p->clamp(static_cast<double>(e.value));
        auto id = p->id;
        auto s = scopeOf(*p, scope);
        auto now = params::get(project, id, s);
        if (id == params::ParamId::ProjectMasterVolume && project.settings.masterVolumePerScene)
        {
            id = params::ParamId::SceneMasterVolume;
            s = scopeOf(params::spec(id), scope);
            now = project.masterVolumeForScene(s.scene.value());
        }
        // FUNKY ROLL shows an old project's BURST until its first edit, which takes it off, as in set().
        const bool legacy = id == params::ParamId::SeqGenRoll &&
                            params::get(project, params::ParamId::SeqGenBurst, s).value_or(0.0) > 0.0;
        if (now && *now == v && ! legacy)
            continue;
        if (motionGesture && s.isTrack())
            motionGesture(e.key, s, v);
        if (cmds.empty())
        {
            const auto first = generateEdits(project, *p, s, v);
            cmds.reserve(first.size() + edits.size() - i);
            addGenerateEdits(cmds, first, edit::Coalesce::Yes);
        }
        if (legacy)
            cmds.push_back(std::make_unique<edit::SetParam>(params::ParamId::SeqGenBurst, s, 0.0, edit::Coalesce::Yes));
        cmds.push_back(std::make_unique<edit::SetParam>(id, s, v, edit::Coalesce::Yes));
    }
    if (! cmds.empty())
        bus_.execute(edit::asOne(onePerSetting(std::move(cmds)), edit::Coalesce::Yes, gesture));
}

const model::StepLock* ModelParamSource::lockAt(const params::ParamSpec& p, std::uint16_t scope, int step) const
{
    if (! p.lockSlot || pattern_ == nullptr || step < 1 || step > base::kStepsPerPattern)
        return nullptr;
    const auto s = scopeOf(p, scope);
    if (! s.isTrack())
        return nullptr;
    const auto& pat = bus_.project()
                          .scenes[static_cast<std::size_t>(s.scene.value())]
                          .patterns[static_cast<std::size_t>(*pattern_ & (base::kPatterns - 1))];
    return pat.lock(step - 1, s.track.value(), *p.lockSlot);
}

bool ModelParamSource::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr && fallback_->lockOf(key, scope, step, value);
    const auto* l = lockAt(*p, scope, step);
    if (l == nullptr)
        return false;
    value = static_cast<float>(l->value);
    return true;
}

int ModelParamSource::lockEndOf(std::string_view key, std::uint16_t scope, int step) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->lockEndOf(key, scope, step) : -1;
    const auto* l = lockAt(*p, scope, step);
    return l != nullptr ? model::lockend::of(l->change) : -1;
}

unsigned ModelParamSource::lockEnds(std::string_view key) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->lockEnds(key) : 0;
    return p->lockSlot ? model::lockend::modes(*p->lockSlot) : 0;
}

void ModelParamSource::setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode)
{
    if (step >= 1 && step <= base::kStepsPerPattern)
        setLockEnds(key, scope, base::stepBit(step - 1), mode);
}

void ModelParamSource::setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode)
{
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ != nullptr)
            fallback_->setLockEnds(key, scope, steps, mode);
        return;
    }
    if (! p->lockSlot || ((model::lockend::modes(*p->lockSlot) >> mode) & 1u) == 0)
        return;
    const auto s = scopeOf(*p, scope);
    std::vector<std::unique_ptr<edit::Command>> edits;
    for (int i = 0; i < base::kStepsPerPattern; ++i)
    {
        if (! steps[i])
            continue;
        const int step = i + 1;
        const auto* l = lockAt(*p, scope, step);
        if (l == nullptr || model::lockend::of(l->change) == mode)
            continue;
        const edit::StepAt at {s.scene, base::PatternIndex {*pattern_ & (base::kPatterns - 1)}, s.track, step - 1};
        edits.push_back(std::make_unique<edit::SetStepLock>(
            at, *p->lockSlot,
            edit::SetStepLock::Lock{l->value, model::lockend::change(mode), l->rollShape, l->takeAt, l->takeStep},
            edit::Coalesce::No));
    }
    bus_.execute(edit::asOne(std::move(edits))); // one undo step for the tap
}

bool ModelParamSource::liveOf(std::string_view key, std::uint16_t scope, float& value) const
{
    return fallback_ != nullptr && fallback_->liveOf(key, scope, value);
}

void ModelParamSource::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ != nullptr)
            fallback_->setLock(key, scope, step, value);
        return;
    }
    const LockEdit one {key, step, value};
    setLocks(scope, {&one, 1});
}

// A turn takes a played LENGTH back to the knob's quarter steps, the next one its way first. Turned down, one shorter
// than the knob goes stays.
static double turnedLength(const params::ParamSpec& spec, double was, double wanted)
{
    if (was < spec.minValue && wanted <= spec.minValue)
        return was;
    const double lines = was / spec.coarseStep;
    const double from = (wanted > was ? std::floor(lines) : std::ceil(lines)) * spec.coarseStep;
    return spec.clamp(std::round((from + wanted - was) / spec.coarseStep) * spec.coarseStep);
}

void ModelParamSource::setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture)
{
    if (edits.empty())
        return;
    bool anyCatalogue = false, anyFallback = false;
    for (const auto& e : edits)
        if (params::find(e.key) != nullptr)
            anyCatalogue = true;
        else
            anyFallback = true;
    if (! anyCatalogue)
    {
        if (fallback_ != nullptr)
            fallback_->setLocks(scope, edits, gesture);
        return;
    }
    if (anyFallback)
    {
        gui::ParamSource::setLocks(scope, edits, gesture);
        return;
    }
    if (pattern_ == nullptr)
        return;
    std::vector<std::unique_ptr<edit::Command>> cmds;
    cmds.reserve(edits.size());
    for (const auto& e : edits)
    {
        const auto* p = params::find(e.key);
        if (p == nullptr || ! p->lockSlot || e.step < 1 || e.step > base::kStepsPerPattern)
            continue;
        const auto s = scopeOf(*p, scope);
        if (! s.isTrack())
            continue;
        edit::StepAt at {s.scene, base::PatternIndex {*pattern_ & (base::kPatterns - 1)}, s.track, e.step - 1};
        edit::SetStepLock::Lock lock;
        lock.value = p->clamp(static_cast<double>(e.value));
        const auto* old = lockAt(*p, scope, e.step);
        if (*p->lockSlot == model::LockSlot::MidiLength)
            lock.value = turnedLength(*p, old != nullptr ? old->value : lock.value, lock.value);
        if (old != nullptr)
        {
            lock.change = old->change; // an edit keeps the lock's end mode
            if (old->value == lock.value)
                continue;
        }
        auto point = std::make_unique<edit::SetStepLock>(at, *p->lockSlot, lock, edit::Coalesce::Yes);
        if (e.automation)
            point->playOnRest(bus_.project());
        cmds.push_back(std::move(point));
        if (*p->lockSlot == model::LockSlot::MidiLength)
            domain::moveNoteLengths(bus_.project(), at, lock.value, cmds);
    }
    bus_.execute(edit::asOne(std::move(cmds), edit::Coalesce::Yes, gesture));
}

int ModelParamSource::clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply)
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->clearLocks(key, scope, steps, apply) : 0;
    const auto s = scopeOf(*p, scope);
    if (! p->lockSlot || pattern_ == nullptr || ! s.isTrack())
        return 0;
    return domain::clearLocks(bus_, {s.scene.value(), *pattern_, s.track.value()}, static_cast<int>(*p->lockSlot),
                              steps, apply);
}

std::string_view ModelParamSource::motionKey(std::string_view key, std::uint16_t scope) const
{
    if (model::pluginmotion::isKey(key))
        return key; // a plug-in's knob names its lane itself (PluginParamView::motionKey)
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->motionKey(key, scope) : std::string_view {};
    if (p->lockSlot && domain::stepNoteLock(*p->lockSlot))
        return {};
    return scopeOf(*p, scope).isTrack() ? p->key : std::string_view {};
}

int ModelParamSource::motionLane(std::string_view key, std::uint16_t scope, int& mark) const
{
    const auto lane = motionKey(key, scope);
    if (lane.empty() || pattern_ == nullptr)
        return -1;
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    const int pattern = *pattern_ & (base::kPatterns - 1);
    const auto& lanes =
        bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].motion;
    for (std::size_t i = 0; i < lanes.size(); ++i)
    {
        const auto& l = lanes[i];
        if (l.pattern != pattern || l.param != lane || l.points.empty())
            continue;
        mark = motionMoving && motionMoving(scene, pattern, track, lane)  ? 3
               : motionTaken && motionTaken(scene, pattern, track, lane) ? 4
               : l.enabled                                               ? 1
                                                                         : 2;
        return static_cast<int>(i);
    }
    return -1;
}
} // namespace app
