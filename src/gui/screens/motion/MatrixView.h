// The grid, list and quick controls refer to the same routes. A target with only a clip has source -1.
#pragma once
#include <array>
#include <span>
#include <string>

namespace gui::screens
{
inline constexpr std::array<const char*, 6> kMatrixNames{"AT", "LFO", "ENV", "VEL", "MIDI", "STRIP"};
struct MatrixRow
{
    std::string id, target, name, device, path, label, detail, base, now;
    int source = -1, amount = 0, low = -100, high = 100, via = -1, clip = -1, locks = 0;
    unsigned eligible = 0;
    bool muted = false, bypassed = false, available = true, readOnly = false, canScale = false;
};
struct MatrixView
{
    enum Action
    {
        Depth,
        Via,
        ViaAmount,
        Mute,
        Details,
        Add,
        Undo
    };
    virtual ~MatrixView() = default;
    virtual std::span<const MatrixRow> rows() const = 0;
    virtual void edit(std::string id, Action action, int value = 0) const = 0;
};
} // namespace gui::screens
