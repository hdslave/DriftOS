// The send hint's rules (domain/SendHint.h).
#include "domain/SendHint.h"

#include "model/Project.h"
#include "model/RibbonLaw.h"

#include <cstddef>

namespace domain::sendhint
{
namespace
{
constexpr std::string_view kSendAmount = "send.amount";

const model::Scene& sceneOf(const model::Project& p, int scene)
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))];
}
const model::Track& trackOf(const model::Project& p, int scene, int track)
{
    return sceneOf(p, scene).tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
}
} // namespace

bool modulated(const model::Project& p, int scene, int track, bool stripActs)
{
    const auto& t = trackOf(p, scene, track);
    if (t.type == model::TrackType::Midi || t.type == model::TrackType::As1)
        return false; // their SEND is the MIDI MIXER's CC: the device plays it
    for (const auto dest : model::kTrackModDestinations) // LFO DEST, DEST 2, ENV DEST, AT DEST
        if (t.lfo.*dest == kSendAmount)
            return true;
    if (t.type == model::TrackType::Sample && t.lfo.useAftertouchMappings)
        for (const auto& place : p.ribbon.aftertouch)
            if (place.target == kSendAmount)
                return true;
    if (stripActs)
        for (const auto& set : p.ribbon.user)
            for (const auto& row : set)
                if (row.target == kSendAmount)
                    return true;
    return false;
}

std::string_view silentReason(const model::Project& p, int scene, int track)
{
    const auto& s = sceneOf(p, scene);
    if (s.routing.fxMode == model::FxMode::Master)
        return kFxModeMaster; // FX MODE MASTER disables the SEND FX: the send bus is silent
    if (s.sendFx.type == model::EffectType::Off)
        return kSendFxNone; // the send bus has no dry path past its effect
    if (p.settings.sendTrackVolume <= 0)
        return kReturnZero;
    const auto& t = trackOf(p, scene, track);
    if (t.send.postFader && t.volume <= 0)
        return kPostVolumeZero;
    return {};
}

Monitor::Hint Monitor::poll(const model::Project& p, int scene, int selected, int applyTo)
{
    const bool all = applyTo == static_cast<int>(model::ribbon::ApplyTo::AllTracks);
    Hint hint;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const std::string_view key = modulated(p, scene, t, all || t == selected) ? silentReason(p, scene, t)
                                                                                  : std::string_view {};
        auto& last = last_[static_cast<std::size_t>(t)];
        if (key == last)
            continue;
        if (! key.empty())
        {
            if (hint.track < 0)
                hint = {t, key, 0};
            else if (key != hint.reason)
                continue; // another reason: told at the next poll
            hint.tracks = static_cast<std::uint16_t>(hint.tracks | 1u << t);
        }
        last = key;
    }
    return hint;
}
} // namespace domain::sendhint
