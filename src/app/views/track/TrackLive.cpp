// The heard VOLUME, PAN, SEND AMOUNT and PITCH of every track (engine::mix::TrackLive in the UI feed) as the live
// values (ParamSource::liveOf) of track.volume, track.pan, send.amount and playback.pitch: the HOME dock, TRACK MENU
// MIXER, PLAYBACK and the MIXER / OUTPUT SETTING strips draw their accent marks from them, so an LFO, ENV, AT, the
// touch strip, a step lock or a motion lane shows where the value is heard now. A layer without keys of its own (no
// spec(): the catalogue keeps serving get and set); the router asks it for live values only. It answers for any track
// of the scene the engine plays; a value nothing moves reads the model's own, so a knob being turned shows no stale
// mark while the engine catches up. It reads the engine's feed at most every kPollMs, and only when asked;
// liveSerial() counts the changes seen, liveSerialOf() a key's, liveSerialAt() a key's on one track. Message thread.
#include "app/EngineHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"

#include "base/Limits.h"
#include "engine/Engine.h"
#include "gui/core/ScreenHost.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace app::track
{
namespace
{
constexpr double kPollMs = 33.0; // ≈ 30 updates a second, as the FX knobs' (FxKeys::kLivePollMs)

enum class Key : std::uint8_t
{
    None,
    Volume,
    Pan,
    Send,
    Pitch
};

Key keyOf(std::string_view key) noexcept
{
    if (key == "track.volume")
        return Key::Volume;
    if (key == "track.pan")
        return Key::Pan;
    if (key == "send.amount")
        return Key::Send;
    if (key == "playback.pitch")
        return Key::Pitch;
    return Key::None;
}

class TrackLiveValues final : public gui::ParamSource
{
public:
    explicit TrackLiveValues(Shared& s) noexcept : sh_(s) {}

    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}

    bool liveOf(std::string_view key, std::uint16_t scope, float& value) const override
    {
        const auto k = keyOf(key);
        if (k == Key::None || sh_.ctx.engine == nullptr || sh_.ctx.bus == nullptr)
            return false;
        poll();
        const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
        if (scene != scene_)
            return false; // another scene's values: the engine does not play them
        const auto bit = static_cast<std::uint16_t>(1u << track);
        const auto i = static_cast<std::size_t>(track);
        switch (k)
        {
        case Key::Volume:
            if ((live_.movedVolume & bit) != 0)
                return value = live_.volume[i], true;
            break;
        case Key::Pan:
            if ((live_.movedPan & bit) != 0)
                return value = live_.pan[i], true;
            break;
        case Key::Send:
            if ((live_.movedSend & bit) != 0)
                return value = live_.send[i], true;
            break;
        case Key::Pitch:
            if ((live_.movedPitch & bit) != 0)
                return value = live_.pitch[i], true;
            break;
        case Key::None:
            return false;
        }
        const auto* p = params::find(key);
        if (p == nullptr)
            return false;
        const auto v = params::get(sh_.project(), p->id,
                                   base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}));
        value = static_cast<float>(v ? *v : p->defaultValue);
        return true;
    }

    std::uint32_t liveSerial() const override
    {
        poll();
        return serial_;
    }
    std::uint32_t liveSerialOf(std::string_view key) const override // only its four keys: an FX page does not redraw
    {
        const auto k = keyOf(key);
        if (k == Key::None)
            return 0;
        poll();
        return keySerial_[index(k)];
    }
    std::uint32_t liveSerialAt(std::string_view key, std::uint16_t scope) const override // one track's: HOME's strip
    {
        const auto k = keyOf(key);
        if (k == Key::None)
            return 0;
        poll();
        return trackSerial_[index(k)][static_cast<std::size_t>(scope & (base::kTracks - 1))];
    }

    void frame(double nowMs) noexcept { frameMs_ = nowMs; } // once per GUI frame (the router's frame hook)

private:
    void poll() const
    {
        if (sh_.ctx.engine == nullptr)
            return;
        if (polledMs_ >= 0.0 && frameMs_ >= polledMs_ && frameMs_ - polledMs_ < kPollMs)
            return;
        polledMs_ = frameMs_;
        const auto feed = sh_.ctx.engine->feed();
        if (feed.trackLive == live_ && static_cast<int>(feed.scene) == scene_)
            return;
        const auto& n = feed.trackLive;
        const bool all = static_cast<int>(feed.scene) != scene_; // another scene's values: every mark may change
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const std::array<bool, kKeys> changed {
                all || ((n.movedVolume ^ live_.movedVolume) & bit) != 0 || n.volume[i] != live_.volume[i],
                all || ((n.movedPan ^ live_.movedPan) & bit) != 0 || n.pan[i] != live_.pan[i],
                all || ((n.movedSend ^ live_.movedSend) & bit) != 0 || n.send[i] != live_.send[i],
                all || ((n.movedPitch ^ live_.movedPitch) & bit) != 0 || n.pitch[i] != live_.pitch[i]};
            for (std::size_t k = 0; k < kKeys; ++k)
                if (changed[k])
                {
                    ++trackSerial_[k][i];
                    ++keySerial_[k];
                }
        }
        live_ = n;
        scene_ = feed.scene;
        ++serial_;
    }
    static constexpr std::size_t kKeys = 4; // Volume … Pitch
    static std::size_t index(Key k) noexcept { return static_cast<std::size_t>(k) - 1; }

    Shared& sh_;
    double frameMs_ = 0.0;
    mutable double polledMs_ = -1.0; // −1 = never
    mutable engine::mix::TrackLive live_ {};
    mutable int scene_ = -1;
    mutable std::uint32_t serial_ = 0;
    mutable std::array<std::uint32_t, kKeys> keySerial_ {};
    mutable std::array<std::array<std::uint32_t, base::kTracks>, kKeys> trackSerial_ {};
};
} // namespace

void registerTrackLive(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<TrackLiveValues>(sh);
    r.addValues(part.get());
    r.addFrame([part](double nowMs) { part->frame(nowMs); }); // the poll clock; keeps the layer alive with the router
}
} // namespace app::track
