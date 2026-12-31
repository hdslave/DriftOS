#include "domain/FrameOps.h"

#include "edit/ChangeSet.h"
#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "model/Scales.h"
#include "params/MasterKey.h"

#include <algorithm>
#include <array>
#include <optional>

namespace domain::frame
{
namespace
{
std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

// The analog slot belongs to the scene override or to the project. Only its owner needs saving.
class SetAfs final : public edit::Command
{
public:
    SetAfs(int scene, model::AfsSettings value, bool coalesce)
        : Command(edit::CommandKind::Other), scene_(scene), value_(std::move(value)), coalesce_(coalesce)
    {
    }
    std::string_view label() const override { return "ANALOG FILTER"; }
    void apply(model::Project& p) override
    {
        if (scene_ >= 0 && p.scenes[at(scene_)].afs)
            *p.scenes[at(scene_)].afs = value_;
        else
            p.settings.afs = value_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetAfs>(scene_, afsOf(before, scene_), coalesce_);
    }
    bool absorbs(const edit::Command& newer) const override
    {
        if (! coalesce_ || newer.kind() != edit::CommandKind::Other)
            return false;
        const auto* o = dynamic_cast<const SetAfs*>(&newer);
        return o != nullptr && o->coalesce_ && o->scene_ == scene_;
    }
    bool isNoOp(const model::Project& p) const override { return afsOf(p, scene_) == value_; }
    void collectChanges(edit::ChangeSet& c) const override
    {
        const auto scope = scene_ < 0 ? base::Scope::project() : base::Scope::ofScene(base::SceneIndex {scene_});
        c.add(edit::StructuralChange {edit::Structure::AnalogFilter, scope, {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    model::AfsSettings value_;
    bool coalesce_;
};
int rootInOctave(int value, int pitchClass, int lo, int hi) noexcept
{
    const int shifted = std::clamp(value, lo, hi) + 6;
    const int octave = (shifted < 0 ? shifted - 11 : shifted) / 12;
    int next = 12 * octave + (pitchClass > 5 ? pitchClass - 12 : pitchClass);
    if (next < lo)
        next += 12;
    if (next > hi)
        next -= 12;
    return next;
}

int pairedScale(int scale, bool minor) noexcept
{
    constexpr int pairs[][2] = {{1, 6}, {8, 9}, {14, 15}}; // Ionian/Aeolian, pentatonic, blues
    for (const auto& pair : pairs)
        if (scale == pair[0] || scale == pair[1])
            return pair[minor ? 1 : 0];
    return scale;
}

void setParam(edit::CommandGroup& edits, params::ParamId id, base::Scope where, int now, int next)
{
    if (next != now)
        edits.add(std::make_unique<edit::SetParam>(id, where, next, edit::Coalesce::Yes));
}

void followKey(edit::CommandGroup& edits, const model::Track& t, base::Scope where, int key, int mode)
{
    if (key <= 0 || key > params::masterKey::kLast || mode == 2)
        return;
    const bool midi = t.type == model::TrackType::Midi || t.type == model::TrackType::As1;
    const int scale = midi ? t.midiScale.type : t.padScale.type;
    if (midi && scale == model::scales::kDrumMap)
        return; // a drum pad plays its assigned MIDI note regardless of the project key
    if (mode == 0 && scale == 0) // Auto leaves chromatic tracks free
        return;
    const int root = params::masterKey::pitchClass(key);
    if (midi)
        setParam(edits, params::ParamId::MidiScaleRoot, where, t.midiScale.rootNote,
                 rootInOctave(t.midiScale.rootNote, root, 0, 119));
    else if (t.playback.stretch != model::StretchMode::Resample)
        setParam(edits, params::ParamId::ScaleKey, where, t.padScale.keyShift,
                 rootInOctave(t.padScale.keyShift, root, model::scales::kMinKeyShift, model::scales::kMaxKeyShift));
    const auto id = midi ? params::ParamId::MidiScaleType : params::ParamId::ScaleType;
    setParam(edits, id, where, scale, pairedScale(scale, params::masterKey::minor(key)));
}

// GENERATE's melodic parts play in one key, so they follow together, unless one of them says OFF. `changed`: a
// track about to follow as `mode` says.
void followTune(edit::CommandGroup& edits, const model::Project& p, base::SceneIndex scene, int key, int changed = -1,
                int mode = 0)
{
    if (key <= 0 || key > params::masterKey::kLast)
        return;
    const auto& tracks = p.scenes[at(scene.value())].tracks;
    const auto plays = [&](base::TrackIndex t) { return model::kit::melodic(tracks[at(t.value())].seq.gen.kitRole); };
    for (const auto t : base::all<base::TrackIndex>())
        if (plays(t) && (t.value() == changed ? mode : tracks[at(t.value())].masterKeyFollow) == 2)
            return;
    for (const auto t : base::all<base::TrackIndex>())
    {
        if (! plays(t))
            continue;
        const auto& g = tracks[at(t.value())].seq.gen;
        const auto where = base::Scope::ofTrack(scene, t);
        setParam(edits, params::ParamId::SeqGenKey, where, g.key, params::masterKey::pitchClass(key));
        if (const int own = g.scale - model::kGenScaleFirst; own >= 0)
            setParam(edits, params::ParamId::SeqGenScale, where, g.scale,
                     model::kGenScaleFirst + pairedScale(own, params::masterKey::minor(key)));
    }
}

} // namespace

std::string_view effectName(model::EffectType t) noexcept
{
    const auto id = engine::fxbank::effectIdOf(t);
    if (id.empty())
        return "NONE";
    const auto* d = fx::EffectRegistry::builtin().find(id);
    return d != nullptr && ! d->name.empty() ? d->name : id;
}

const model::AfsSettings& afsOf(const model::Project& p, int scene) noexcept
{
    if (scene >= 0 && scene < base::kScenes && p.scenes[at(scene)].afs)
        return *p.scenes[at(scene)].afs;
    return p.settings.afs;
}

std::unique_ptr<edit::Command> setAfs(const model::Project& p, int scene, const model::AfsSettings& value, bool coalesce)
{
    const int s = scene >= 0 && scene < base::kScenes && p.scenes[at(scene)].afs ? scene : -1;
    if (afsOf(p, s) == value)
        return nullptr;
    return std::make_unique<SetAfs>(s, value, coalesce);
}

std::unique_ptr<edit::Command> setMasterKey(const model::Project& p, int index)
{
    if (index < 0 || index > params::masterKey::kLast)
        return nullptr;
    auto edits = std::make_unique<edit::CommandGroup>("MASTER KEY", edit::Coalesce::Yes);
    setParam(*edits, params::ParamId::ProjectMasterKey, base::Scope::project(), p.settings.masterKey, index);
    if (index != 0)
        for (const auto scene : base::all<base::SceneIndex>())
        {
            for (const auto track : base::all<base::TrackIndex>())
            {
                const auto& t = p.scenes[at(scene.value())].tracks[at(track.value())];
                followKey(*edits, t, base::Scope::ofTrack(scene, track), index, t.masterKeyFollow);
            }
            followTune(*edits, p, scene, index);
        }
    if (edits->empty())
        return nullptr;
    return edits;
}

std::unique_ptr<edit::Command> setMasterKeyFollow(const model::Project& p, base::Scope where, int mode)
{
    if (! where.isTrack() || mode < 0 || mode > 2)
        return nullptr;
    const auto& t = p.scenes[at(where.scene.value())].tracks[at(where.track.value())];
    auto edits = std::make_unique<edit::CommandGroup>("MASTER KEY FOLLOW", edit::Coalesce::Yes);
    setParam(*edits, params::ParamId::TrackMasterKeyFollow, where, t.masterKeyFollow, mode);
    followKey(*edits, t, where, p.settings.masterKey, mode);
    if (model::kit::melodic(t.seq.gen.kitRole))
        followTune(*edits, p, where.scene, p.settings.masterKey, where.track.value(), mode);
    if (edits->empty())
        return nullptr;
    return edits;
}

namespace
{
using Q = model::QuantizeUnit;
constexpr std::array<Q, kRecordQuantizeCount> kRecordQuantizeUnits {Q::Off,  Q::ThirtySecond,  Q::SixteenthTriplet,
                                                                    Q::Step, Q::EighthTriplet, Q::Eighth};
} // namespace

model::QuantizeUnit recordQuantizeUnit(int index) noexcept
{
    return kRecordQuantizeUnits[static_cast<std::size_t>(std::clamp(index, 0, kRecordQuantizeCount - 1))];
}

int recordQuantizeIndex(model::QuantizeUnit u) noexcept
{
    for (int i = 0; i < kRecordQuantizeCount; ++i)
        if (kRecordQuantizeUnits[static_cast<std::size_t>(i)] == u)
            return i;
    return kRecordQuantizeCount - 1; // BEAT, BAR, PATTERN: a coarser grid than the list has, its coarsest entry
}
} // namespace domain::frame
