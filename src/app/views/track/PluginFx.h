// The PLUGIN FX slots on the effect pages (freesp16 PR #16's FX panel for a plug-in; plan §10.2), over
// app/PluginHost's FX slots (plugin::host::PluginFxSlots, engine::fxbank slot order):
//   view "fx.pluginSelect"   SELECT EFFECT PLUGIN: the effect-capable plug-ins of the last scan (an audio effect with a
//                            1–2 channel main input and an output, declaring the audio-effect feature), A→Z, and each
//                            slot's selection (starts a scan only if none has run)
//   view "fx.pluginSelect.peek"  the same, without starting a scan: SELECT FX's PLUGIN caption, which must not scan
//                            when the effect list opens (before any scan: no plug-ins, not scanned)
//   command fx.pluginSelect  a = FxSlot, b = scope, c = the index (−1 NONE) → domain::selectFxPlugin (one undo step)
//   view "fx.plugin"         gui/screens/effects/FxPluginView.h: per slot of the selected track the plug-in's name,
//                            loaded, screen, editor, page, its PRESETS source (app/PluginPresets over
//                            PluginHost::presetFxSlot: the tracks' library); the open EDITOR's pixels
//   commands fx.plugin.page / .editor / .touch / .selector (gui/screens/effects/Commands.md)
//   keys "<slot>.plugin.c1" … "c6" a parameter layer: slots 1–6 of the live plug-in's current remote-control page
//                            (RemoteControls): name, range, stepped, the plug-in's value text; a value set is the
//                            encoder's turn of the difference (one gesture, ended after a pause), never a jump
// The editor's screen is rendered by a frame hook while it is open, and closed there once no effect page shows it
// (another screen, another scene, another track for an insert; SEND and MASTER belong to no track, so theirs stays
// open and shown across a track change); one EDITOR is open at a time. A preset load replaces
// the slot's instance: the EDITOR opens on the new one. Message thread.
#pragma once

#include "app/PluginPresets.h"

#include "gui/core/ScreenHost.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/PluginXy.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
class PluginScreen;
class RemoteControls;
class Instance;
} // namespace plugin::clap

namespace app
{
class UiRouter;
}

namespace app::track
{
struct Shared;

class PluginFx final : public gui::ParamSource, public gui::screens::PluginXySource
{
public:
    explicit PluginFx(Shared& shared);
    void registerWith(UiRouter& r); // the views, commands, the frame hook and this key layer

    // The six knob keys of PLUGIN slot `slot` (FxSlot order) of the selected track: its page's slots 1–5 and `mixKey`,
    // or slots 1–6 while its EDITOR is open. `shifted` = SHIFT's: page slots 7–8 on knobs 1–2 and, under `mixKey`,
    // slot 6 on knob 6; the other knobs keep their key (shiftFallback). Returns StripSpec::shiftFine.
    std::uint8_t columns(int slot, std::string_view mixKey, std::array<std::string_view, 6>& out,
                         std::array<std::string_view, 6>& shifted) const;
    std::uint32_t changes(int slot) const; // what columns() and the knobs' specs depend on (fx.slots' change hash)
    // The presets of PLUGIN slot `slot`'s plug-in (FxSlot order; null: no plug-in host).
    gui::PresetSource* presets(int slot);

    static bool parse(std::string_view key, int& slot, int& control) noexcept;

    // gui::ParamSource ("<slot>.plugin.c<n>")
    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool reset(std::string_view key, std::uint16_t scope) override;
    std::string_view motionKey(std::string_view key, std::uint16_t scope) const override; // an insert's parameter

    struct Key // one knob key's column (stable address: the format context)
    {
        gui::ColumnSpec spec;
        std::string label;
        const PluginFx* owner = nullptr;
        int slot = 0, control = 0;
        std::string motionKey; // of parameter `motionId` of the instance `motionOf`
        std::uint32_t motionId = UINT32_MAX;
        const plugin::clap::Instance* motionOf = nullptr;
        std::uint64_t motionGeneration = 0;
    };

private:
    struct Live // a slot's live handles (null: not live)
    {
        plugin::clap::RemoteControls* controls = nullptr;
        plugin::clap::PluginScreen* screen = nullptr;
        plugin::clap::Instance* instance = nullptr;
        std::uint64_t generation = 0;
    };
    Live live(int slot, int scene, int track) const;
    static int formatControl(const void* ctx, float v, char* buf, int size) noexcept; // ctx = a Key

    const gui::popups::FxPluginSelectView* fillSelect(bool scan); // scan: start the first scan if none ran yet
    bool choose(const gui::UiCommand& c);
    const gui::screens::FxPluginView* fillView();
    bool editor(const gui::UiCommand& c);
    bool page(const gui::UiCommand& c);
    bool touch(const gui::UiCommand& c);
    bool selector(const gui::UiCommand& c);
    void frame(double nowMs);
    void closeEditor();
    bool editorOpen() const;
    bool usesPanelKnobs(int slot) const;
    bool editorOf(int slot, int scene, int track) const; // the open EDITOR is this slot's (a bus slot's: any track)

    struct TouchOrigin
    {
        std::string_view page;
        std::uint32_t popupSerial = 0;
        bool operator==(const TouchOrigin&) const = default;
    };
    TouchOrigin touchOrigin() const;
    bool touchInterrupted(TouchOrigin origin) const;
    TouchOrigin editorTouchOrigin_;

    using XyTarget = gui::screens::PluginXyTarget;
    XyTarget bind(int slot, int scope) const override;
    std::uint64_t revision(XyTarget) const override;
    gui::screens::PluginXyState read(XyTarget) const override;
    std::vector<gui::screens::PluginXyChoice> choices(XyTarget) const override;
    bool assign(XyTarget, int axis, std::uint32_t id) override;
    void touchPad(XyTarget, int phase, float x, float y) override;
    plugin::clap::Instance* xyInstance(XyTarget, bool requireSelected = true) const;
    void endPadGesture();
    gui::screens::PluginXyView xyView_{this};
    struct PadGesture
    {
        XyTarget target;
        std::array<std::uint32_t, 2> ids{UINT32_MAX, UINT32_MAX};
        TouchOrigin origin;
    };
    PadGesture padGesture_;

    Shared& sh_;
    mutable std::map<std::string, Key, std::less<>> keys_;
    // SELECT EFFECT PLUGIN
    struct Owned
    {
        std::string id, name, vendor, path, version, description;
    };
    std::uint64_t generation_ = ~std::uint64_t{0};
    std::vector<Owned> owned_;
    std::vector<gui::popups::FxPluginChoice> choices_;
    gui::popups::FxPluginSelectView select_;
    // fx.plugin
    gui::screens::FxPluginView view_;
    std::array<std::string, base::kFxSlotCount> names_, pages_, ids_;
    std::array<std::unique_ptr<PresetSource>, base::kFxSlotCount> presets_; // per FxSlot, made with the host
    // The open EDITOR's image: a serial of its own, and the rectangles its last render changed.
    std::uint64_t imageSerial_ = 0;
    std::vector<gui::ImageRect> imageDirty_;
    // The open EDITOR (scene −1 = none).
    struct Editor
    {
        int scene = -1, track = 0, slot = 0;
        std::uint64_t generation = 0;
    };
    Editor editor_;
};
// When SHIFT has a column of its own, each empty SHIFT column takes the unshifted column's key, so SHIFT turns that
// control finely instead of nothing (a plug-in instrument's page does the same). Returns the mask of those columns.
std::uint8_t shiftFallback(const std::array<std::string_view, 6>& columns,
                           std::array<std::string_view, 6>& shifted) noexcept;
} // namespace app::track
