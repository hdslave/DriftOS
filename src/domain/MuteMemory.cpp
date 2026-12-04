#include "domain/MuteMemory.h"

#include "edit/ChangeSet.h"
#include "params/Params.h"

#include <string>
#include <utility>

namespace domain::mutes
{
namespace
{
using model::mutes::Layers;
std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }
int wrap(int v, int n) noexcept { return ((v % n) + n) % n; }

void write(model::Scene& sc, Flag flag, const Layers& l) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = sc.tracks[at(t)];
        (flag == Flag::Mute ? track.mute : track.solo) = (l.scene >> t & 1u) != 0;
        for (int q = 0; q < base::kPatterns; ++q)
        {
            auto& pat = sc.patterns[at(q)];
            (flag == Flag::Mute ? pat.trackMutes : pat.trackSolos)[at(t)] = (l.patterns[at(q)] >> t & 1u) != 0;
        }
    }
}

// Both layers of one flag of a scene, as one exact undo step. The tracks' own flags reach the engine as parameters, the
// patterns' masks as masks alone (Structure::Masks: the scene is not installed again, so its FX locks and voices go on).
class SetLayers final : public edit::Command
{
public:
    SetLayers(int scene, Flag flag, const Layers& to, std::uint16_t tracks, std::uint32_t patterns, std::string label)
        : Command(edit::CommandKind::Other), scene_(scene), flag_(flag), to_(to), tracks_(tracks), patterns_(patterns),
          label_(std::move(label))
    {
    }
    std::string_view label() const override { return label_; }
    void apply(model::Project& p) override { write(p.scenes[at(scene_)], flag_, to_); }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetLayers>(scene_, flag_, layersOf(before, flag_, scene_), tracks_, patterns_, label_);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        const auto id = flag_ == Flag::Mute ? params::ParamId::TrackMute : params::ParamId::TrackSolo;
        const base::SceneIndex scene {scene_};
        for (int t = 0; t < base::kTracks; ++t)
            if ((tracks_ >> t & 1u) != 0)
                c.add(edit::ParamChange {id, base::Scope::ofTrack(scene, base::TrackIndex {t})});
        for (int q = 0; q < base::kPatterns; ++q)
            if ((patterns_ >> q & 1u) != 0)
                c.add(edit::StructuralChange {edit::Structure::Masks, base::Scope::ofScene(scene),
                                              base::PatternIndex {q}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + label_.capacity(); }

private:
    int scene_;
    Flag flag_;
    Layers to_;
    std::uint16_t tracks_;
    std::uint32_t patterns_;
    std::string label_;
};
} // namespace

Layers layersOf(const model::Project& p, Flag flag, int scene) noexcept
{
    const auto& sc = p.scenes[at(wrap(scene, base::kScenes))];
    Layers l;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = sc.tracks[at(t)];
        if (flag == Flag::Mute ? track.mute : track.solo)
            l.scene = static_cast<std::uint16_t>(l.scene | 1u << t);
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto& pat = sc.patterns[at(q)];
            if ((flag == Flag::Mute ? pat.trackMutes : pat.trackSolos)[at(t)])
                l.patterns[at(q)] = static_cast<std::uint16_t>(l.patterns[at(q)] | 1u << t);
        }
    }
    return l;
}

bool on(const model::Project& p, Flag flag, int scene, int pattern, int track) noexcept
{
    const auto& sc = p.scenes[at(wrap(scene, base::kScenes))];
    const auto t = at(wrap(track, base::kTracks));
    const auto& pat = sc.patterns[at(wrap(pattern, base::kPatterns))];
    return flag == Flag::Mute ? sc.tracks[t].mute || pat.trackMutes[t] : sc.tracks[t].solo || pat.trackSolos[t];
}

bool anySolo(const model::Project& p, int scene, int pattern) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
        if (on(p, Flag::Solo, scene, pattern, t))
            return true;
    return false;
}

std::unique_ptr<edit::Command> change(const model::Project& p, Memory memory, Flag flag, int scene, int pattern,
                                      std::uint16_t set, std::uint16_t clear, std::string_view label)
{
    scene = wrap(scene, base::kScenes);
    const auto before = layersOf(p, flag, scene);
    const auto after = model::mutes::change(before, memory, wrap(pattern, base::kPatterns), set, clear);
    if (after == before)
        return nullptr;
    std::uint32_t patterns = 0;
    for (int q = 0; q < base::kPatterns; ++q)
        if (after.patterns[at(q)] != before.patterns[at(q)])
            patterns |= 1u << q;
    const auto tracks = static_cast<std::uint16_t>(after.scene ^ before.scene);
    return std::make_unique<SetLayers>(scene, flag, after, tracks, patterns, std::string(label));
}

std::unique_ptr<edit::Command> set(const model::Project& p, Memory memory, Flag flag, int scene, int pattern, int track,
                                   bool want)
{
    const auto bit = static_cast<std::uint16_t>(1u << wrap(track, base::kTracks));
    return change(p, memory, flag, scene, pattern, want ? bit : 0, want ? 0 : bit, flag == Flag::Mute ? "MUTE" : "SOLO");
}
} // namespace domain::mutes
