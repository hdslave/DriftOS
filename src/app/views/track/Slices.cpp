// SET SLICE (setslice/Commands.md): view "slices" — the selected track's slice grid in the current scene resolved
// against the buffer it plays (domain/SliceEdits slicePoints) — and the commands slice.add, slice.delete,
// slice.move (coarse: snapped to a zero crossing within ±5 ms, SLC-006), slice.moveFine, slice.area, and
// slice.setCount (GRID SLICE's choice: a = track, b = 2 … 64; the popup asks before discarding edited points).
// The engine's slice map follows through the sample hook (app/SampleHost installSlices).
#include "app/views/track/TrackShared.h"

#include "domain/SliceEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/screens/setslice/SliceView.h"
#include "model/Project.h"

#include <array>
#include <memory>

namespace app::track
{
namespace
{
struct SlicesPart
{
    explicit SlicesPart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SliceView view;
    std::array<std::int64_t, domain::slice::kMaxSlices> starts {};
    model::SliceSettings viewedSettings;
    std::int64_t viewedFrames = -1;
    int hitScene = -1, hitTrack = -1, hitSlice = -1;
    std::uint64_t hitSerial = 0, hitGeneration = 0;

    const model::SliceSettings& settings(int track) const noexcept
    {
        return sh.project()
            .scenes[static_cast<std::size_t>(sh.scene())]
            .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
            .slices;
    }
    std::int64_t frames(int track) const noexcept
    {
        const auto* b = sh.buffer(track);
        return b != nullptr ? b->frames : 0;
    }

    const gui::screens::SliceView* fill()
    {
        const int t = sh.track();
        const auto& s = settings(t);
        const auto n = frames(t);
        const auto hit = hitScene == sh.scene() && hitTrack == t && hitGeneration == sh.bus().generation()
                             ? hitSerial : 0;
        // SET SLICE and the panel lamps share this view. Leave a steady grid alone between frames.
        if (viewedFrames == n && view.hitSerial == hit && viewedSettings == s)
            return &view;
        viewedFrames = n;
        viewedSettings = s;
        const auto pts = domain::slice::slicePoints(s, n);
        view = {};
        view.gridCount = domain::slice::gridCountOf(s);
        view.customPoints = s.gridStart != 0;
        view.hitSerial = hit;
        if (hit != 0 && hitSlice < pts.count)
            view.lastPadSlice = hitSlice;
        for (int i = 0; i < pts.count; ++i)
        {
            const auto& p = pts.point[static_cast<std::size_t>(i)];
            starts[static_cast<std::size_t>(i)] = p.frame;
            view.colours[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(domain::slice::sliceColour(s, i));
            if (domain::slice::colourOverride(s, i) >= 0)
                view.colourOverrides |= std::uint64_t {1} << i;
            if (p.grid < 0 || p.moved)
            {
                view.edited |= std::uint64_t {1} << i;
                view.customPoints = true;
            }
            if (p.grid < 0 && i > 0)
                view.deletable |= std::uint64_t {1} << i;
        }
        view.starts = {starts.data(), static_cast<std::size_t>(pts.count)};
        view.canAdd = domain::slice::canAdd(s, n);
        const auto area = domain::slice::padArea(s, pts.count > 0 ? pts.count : view.gridCount);
        view.area = area.position;
        view.lastArea = area.last;
        view.areaStride = area.stride;
        return &view;
    }

    bool selectPad(int pad)
    {
        if (pad < 0 || pad >= base::kPads)
            return false;
        const auto* v = fill();
        const int index = v->area * v->areaStride + pad;
        if (static_cast<std::size_t>(index) >= v->starts.size())
            return false;
        hitScene = sh.scene();
        hitTrack = sh.track();
        hitSlice = index;
        hitGeneration = sh.bus().generation();
        ++hitSerial;
        return true;
    }

    bool move(const gui::UiCommand& c, bool fine)
    {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::movePoint(sh.bus(), sh.scene(), t, c.b, c.c, frames(t), fine ? nullptr : sh.buffer(t));
    }
};
} // namespace

void registerSlices(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SlicesPart>(sh);
    r.addView("slices", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("slice.add", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        const auto n = part->frames(t);
        const auto at = domain::slice::addFrame(part->settings(t), c.b, c.c, n);
        return domain::slice::addPoint(part->sh.bus(), part->sh.scene(), t, at, n);
    });
    r.addCommand("slice.delete", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::deletePoint(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.move", [part](const gui::UiCommand& c) { return part->move(c, false); });
    r.addCommand("slice.moveFine", [part](const gui::UiCommand& c) { return part->move(c, true); });
    r.addCommand("slice.area", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setArea(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.selectPad", [part](const gui::UiCommand& c) { return part->selectPad(c.a); });
    r.addCommand("slice.setColour", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setSliceColour(part->sh.bus(), part->sh.scene(), t, c.b, c.c, part->frames(t));
    });
    r.addCommand("slice.setCount", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setCount(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
}
} // namespace app::track
