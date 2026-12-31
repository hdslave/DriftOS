// The GUI's ParamSource over the document (plan §12.2): values by catalogue key read from the model, written through
// the CommandBus (so every knob turn is an undoable SetParam and reaches the engine through domain::EngineSync), step
// locks through SetStepLock on the current pattern. Keys outside the catalogue (machine settings, effect knobs) go to
// the fallback source when one is set (null: unknown here).
//
// GUI scope (UiState::trackScope): scene in bits 4–7, track in bits 0–3; a Scene or Project parameter ignores the
// bits it does not use. Bank/program pickers can pin a pattern with its 1-based index in bits 8–15. Message thread only.
#pragma once

#include "base/Types.h"
#include "gui/core/ScreenHost.h"
#include "model/MuteLayers.h"

#include <functional>
#include <utility>

namespace edit
{
class CommandBus;
}
namespace model
{
struct StepLock;
}
namespace params
{
struct ParamSpec;
}

namespace app
{
class ModelParamSource final : public gui::ParamSource
{
public:
    // `pattern` (0-based) = the pattern whose step locks the strip edits while a step is held: the UI's current one.
    explicit ModelParamSource(edit::CommandBus& bus, const int* pattern = nullptr) noexcept : bus_(bus), pattern_(pattern)
    {
    }
    void setTrackTypeGuard(std::function<bool(int, int)> guard) { trackTypeGuard_ = std::move(guard); }
    void setFallback(gui::ParamSource* f) noexcept { fallback_ = f; }
    std::function<void(std::string_view, base::Scope, double)> motionGesture;
    // A TRACK TYPE change took this many devices out of the track's chain, which is shorter now.
    std::function<void(int)> devicesRemoved;
    // GENERATE's beats: true while the screen sets only the selected track's part of the kit.
    std::function<bool()> generatePart;
    // MUTE / SOLO MEMORY: where track.mute / track.solo edits go (unset: the tracks' own flags). Either way they read
    // as the engine plays them in the current pattern: the track's flag or the pattern's.
    std::function<model::mutes::Memory()> muteMemory;
    // MOTION RECORD: a move of (scene, pattern, track, lane key) records now (the M badges' REC mark), or a control
    // took that lane over with REC off (their dim mark); null = never.
    std::function<bool(int, int, int, std::string_view)> motionMoving, motionTaken;

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    bool stockEnvelopeTiming(std::uint16_t scope) const noexcept override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool reset(std::string_view key, std::uint16_t scope) override;
    void setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture = 0) override;
    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override; // keeps the end mode
    void setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture = 0) override;
    int clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply = true) override;
    // Lock end modes (model/LockEnds.h): VOLUME, PAN, SEND AMOUNT and MUTE locks are STEP or LATCH.
    int lockEndOf(std::string_view key, std::uint16_t scope, int step) const override;
    unsigned lockEnds(std::string_view key) const override;
    void setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode) override;
    void setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode) override;
    // The live values come from the layers behind (the fallback), the catalogue's too: the engine's heard values are
    // not the model's (app/views/track/TrackLive.cpp).
    bool liveOf(std::string_view key, std::uint16_t scope, float& value) const override;
    std::uint32_t liveSerial() const override { return fallback_ != nullptr ? fallback_->liveSerial() : 0; }
    std::uint32_t liveSerialOf(std::string_view key) const override
    {
        return fallback_ != nullptr ? fallback_->liveSerialOf(key) : 0;
    }
    std::uint32_t liveSerialAt(std::string_view key, std::uint16_t scope) const override
    {
        return fallback_ != nullptr ? fallback_->liveSerialAt(key, scope) : 0;
    }
    std::string_view motionKey(std::string_view key, std::uint16_t scope) const override;
    int motionLane(std::string_view key, std::uint16_t scope, int& mark) const override;

private:
    void setKit(const params::ParamSpec&, base::Scope, double value, std::uint64_t gesture = 0);
    void setRole(const params::ParamSpec&, base::Scope, double value, std::uint64_t gesture = 0);
    // The catalogue parameter's lock at a 1-based step of the current pattern (null: none, or not a track lock).
    const model::StepLock* lockAt(const params::ParamSpec&, std::uint16_t scope, int step) const;
    edit::CommandBus& bus_;
    const int* pattern_;
    std::function<bool(int, int)> trackTypeGuard_;
    gui::ParamSource* fallback_ = nullptr;
};
} // namespace app
