// The 4 × 4 TrackTile grid of HOME and TRACK SETTING (v1 ui/screens/home/TrackGrid.h; home.md, track-setting.md;
// UID-500…504, UID-525…531): tiles in pad order at the fixed grid (layout::trackTile), selection following taps and
// the rotary (wraps 1 → 16), trigger flashes and mini levels from the feeds (UID-503). HOME opens TRACK MENU on a
// second tap or a rotary push (UID-155, UI-401). In TRACK SETTING, choose a pair of pads to exchange their tracks.
#pragma once

#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/widgets/LoadingWave.h"
#include "gui/widgets/TrackTile.h"

#include <array>

namespace gui::screens
{
class TrackGrid final : public Widget, public StripOwner
{
public:
    TrackGrid(const BodyArgs&, TrackTileModel::Variant) noexcept;
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool handle(const hal::ControlEvent&, UiContext&) override;
    bool dirty(double nowMs) const override;
    const StripSpec* contextualStrip() const override;
    std::string_view stripTab() const override;
    const ColumnSpec* stripSpec(std::string_view key) const override;
    void stripColumn(int column, ParamColumnModel& model) const override;
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override;
    UiCommand stripTapCommand(int column) const override;
    bool stripReset(int column, std::string_view key) override;
    // The tile model of track t at nowMs (also used by the tests).
    TrackTileModel model(int track, const UiContext&) const noexcept;

private:
    RectF tileBounds(int track, const UiContext&) const noexcept;
    const PluginPageView* pluginPage() const;
    mutable std::array<PluginKnob, 2> pluginKnobs_{};
    mutable std::uint16_t pluginKnobScope_ = 0;
    mutable std::uint64_t drawnPluginChanges_ = 0;
    void swapSelection(int picked);
    void readTrigFlash(double nowMs) const; // TRACK TRIG FLASH (UTILITY › DISPLAY) into trigFlash_
    int sourceScene_ = -1;
    int sourceTrack_ = 0;
    ScreenHost* host_;
    TrackTileModel::Variant variant_;
    LoadingWave wave_ {52, 24};
    mutable std::array<char[12], base::kTracks> vel_ {}, choke_ {};
    mutable bool trigFlash_ = true;           // TRACK TRIG FLASH: ON unless set OFF (readTrigFlash)
    mutable double trigFlashReadMs_ = -1e12; // when readTrigFlash last read the setting
};

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec&, const BodyArgs&);
} // namespace gui::screens
