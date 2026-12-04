// The GUI's ParamSource over the document (plan §12.2): values by catalogue key read from the model, written through
// the CommandBus (so every knob turn is an undoable SetParam and reaches the engine through domain::EngineSync), step
// locks through SetStepLock on the current pattern. Keys outside the catalogue (machine settings, effect knobs) go to
// the fallback source when one is set (null: unknown here).
//
// GUI scope (UiState::trackScope): scene in bits 4–7, track in bits 0–3; a Scene or Project parameter ignores the
// bits it does not use. Message thread only.
#pragma once

#include "base/Types.h"
#include "gui/core/ScreenHost.h"

#include <functional>
#include <utility>

namespace edit
{
class CommandBus;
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
    // MOTION RECORD: a move of (scene, pattern, track, lane key) records now (the M badges' REC mark), or a control
    // took that lane over with REC off (their dim mark); null = never.
    std::function<bool(int, int, int, std::string_view)> motionMoving, motionTaken;

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    bool stockEnvelopeTiming(std::uint16_t scope) const noexcept override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override;
    std::string_view motionKey(std::string_view key, std::uint16_t scope) const override;
    int motionLane(std::string_view key, std::uint16_t scope, int& mark) const override;

private:
    edit::CommandBus& bus_;
    const int* pattern_;
    std::function<bool(int, int)> trackTypeGuard_;
    gui::ParamSource* fallback_ = nullptr;
};
} // namespace app
