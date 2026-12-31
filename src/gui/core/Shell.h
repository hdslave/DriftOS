// The GUI shell (v1 ui/shell/Shell.h; plan §12.2): owns the frame regions (StatusRow, ContextBar, KnobStrip), the
// current screen's rail, body and meter, the navigation (Navigator), the knob-strip binding and the input dispatch.
// frame() builds one DrawList of the whole canvas; dispatch() takes control events in the hal vocabulary.
//
// The frame, in v1's order: canvas background; body (rail items, meter, body component; a new screen fades in
// over motion.slow); the static chrome (status row, context bar, knob strip); the popup stack (a scrim under
// each modal level, open / close fade + 8 lpx rise, UID-065/914); caution chips and the toast above the scrim.
//
// Popups (v1 Shell popup stack, popups-and-feedback.md): open(id) presents a registered PopupSpec (its own factory,
// else the generic popup of its kind); ScreenHost::showList … push request popups. The top popup takes every
// non-performance event (pads, transport and unbound encoders reach the screen, UID-913); a popup with bindings
// rebinds the knob strip (UID-125). Popups allocate when they open.
//
// Lock end modes (after tristantinus's SP-16 APP): while a step is held, a tap on a strip column that holds a lock on
// the held step (a touch that does not turn it) cycles that lock's end mode (STEP → LATCH → RING on an insert knob,
// STEP ↔ LATCH on the mixer's; ParamSource::cycleLockEnd), and the column shows LATCH or RING under its value.
//
// Message thread only. No allocation per frame after warm-up (fixed text buffers, reserved lists).
#pragma once

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Navigator.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TextScroll.h"
#include "gui/core/TouchStripView.h"
#include "gui/core/UiState.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/KnobStrip.h"
#include "gui/widgets/RailItem.h"
#include "gui/widgets/StatusRow.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gui
{
class Toast;
class Progress;

struct ShellConfig
{
    const ScreenRegistry* screens = nullptr; // required
    const BodyRegistry* bodies = nullptr;    // required
    const PopupRegistry* popups = nullptr;   // the ids open() presents as popups (null: none)
    ParamSource* values = nullptr;           // required
    TextMeasure measure{};
    std::function<void(const std::string&)> log{};        // one line per navigation / input (emulator traces)
    std::function<bool(const UiCommand&)> commands{};     // the domain's command handler (UiCommand)
    std::function<const void*(std::string_view)> views{}; // ScreenHost::view (the viewmodel's structs)
};

class Shell final : public ScreenHost, private PopupPresenter
{
public:
    explicit Shell(ShellConfig);
    ~Shell() override;
    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;

    void frame(DrawList&, double nowMs, float textScale = 0.625f, std::optional<TextScrollTick> scrollTick = {});
    // The time now, also on a tick that draws nothing: a toast or popup raised before the next frame opens at it.
    void setNow(double nowMs) noexcept { nowMs_ = std::max(nowMs_, nowMs); }
    void setRefresh(double ms) noexcept { refreshMs_ = ms; } // UiContext::refreshMs for the frames to come
    void dispatch(const hal::ControlEvent&, double nowMs);
    bool dirty(double nowMs, std::optional<TextScrollTick> scrollTick = {}) const;
    // Something lay over the whole screen until now (the boot film): what is open is there at once, and a toast's time
    // starts again.
    void uncovered(double nowMs);
    bool textScrollPending() const noexcept
    {
        return (animateTrackText_ && trackTextWakeStep_ != kNoTextWake) || popupTextWakeStep_ != kNoTextWake;
    }

    Navigator& navigator() noexcept { return nav_; }
    FocusState& focus() noexcept { return focus_; }
    const KnobStrip& strip() const noexcept { return strip_; }
    bool hasPluginStrip();
    const ContextBar& contextBar() const noexcept { return contextBar_; }
    Widget* body() noexcept { return body_.get(); }
    EngineFeeds& feeds() noexcept { return feeds_; }
    int popupDepth() const noexcept; // modal popups open
    PopupWidget* topPopup() noexcept;
    bool blocksNavigation() const noexcept;
    int closingPopups() const noexcept { return static_cast<int>(closing_.size()); } // close fades still running
    // A physical keyboard (host preview): text goes to a text popup (UI-122); false when nothing consumed it.
    bool typeText(std::string_view utf8);
    bool textKey(TextKey);
    // UTILITY › DSP USAGE, asked once a second while the readout is shown: the audio device's average DSP load since
    // the previous call (1 = the callback took all the real time, -1 = no device or no period) and its xrun count.
    struct DspLoad
    {
        float load = -1;
        std::uint64_t xruns = 0;
    };
    void setDspLoadSource(std::function<DspLoad()> source) { dspLoad_ = std::move(source); }

    // ScreenHost
    bool open(std::string_view id) override;
    void back() override;
    void backFromButton(); // the context bar's BACK (slot A): BACK, or straight to LeaveGuard::backButtonTarget
    void closeCurrent();
    void home() override;
    bool undoRedo(bool undo);
    void selectTrack(int track1Based) override;
    void bindStrip(const StripSpec*) override;
    void setStepCopy(int source, int destination) noexcept;
    void showToast(std::string_view text) override;
    Toast* showToast(ToastRequest) override;
    void restartTextScroll() override { restartTrackText_ = true; }
    void requestRedraw() override { changedSinceFrame_ = true; }
    void showList(ListRequest) override;
    void showOptionList(std::string_view key) override;
    void showSetting(SettingRequest) override;
    void showGrid(GridRequest) override;
    void showMessage(MessageRequest) override;
    void showDialog(DialogRequest) override;
    Progress* showProgress(ProgressRequest) override;
    PopupWidget* showPopup(std::unique_ptr<PopupWidget>) override;
    void setCaution(std::string_view id, std::string_view text) override;
    void clearCaution(std::string_view id) override;
    void dragColumn(int column0) override;
    bool command(const UiCommand& c) override { return commands_ && commands_(c); }
    const void* view(std::string_view name) const override { return views_ ? views_(name) : nullptr; }
    UiState& state() override { return state_; }
    const EngineFeeds& feeds() const override { return feeds_; }
    ParamSource& values() override { return *values_; }
    const ScreenSpec& current() const override { return nav_.current(); }
    bool popupOpen() const override;

private:
    // PopupPresenter (Navigator::open of a popup id, BACK, HOME)
    bool present(std::string_view id) override;
    void dismissTop() override;
    void dismissAll() override;
    bool popupKnown(std::string_view id) const { return popups_ != nullptr && popups_->find(id) != nullptr; }
    bool presentSpec(const PopupSpec&);
    void presentEnum(std::string_view key, std::uint16_t scope); // an Option rail item's enum as a ListPopup
    bool popupHandle(const hal::ControlEvent&, UiContext&);
    PopupWidget* pushPopup(std::unique_ptr<PopupWidget>);
    void eraseClosedPopups();
    void showCautions();
    void buildPopups(DrawList&, const tokens::Palette&, UiContext&, double nowMs);

    APP_PRINTF_FORMAT(2, 3) void log(const char* fmt, ...) const;
    void enterScreen(double nowMs);
    void resolveStrip();
    void updateFrameModels(double nowMs);
    bool dspShown() const; // ui.showDsp is ON
    static bool midiLit(double atMs, double nowMs) noexcept; // IN or OUT, whose last message passed at `atMs`
    void updateStripModel(double nowMs);
    std::string_view muteModeSummary();
    void turnEncoder(int n0, int detents, double nowMs);
    bool tapLockEnd(int n0); // a tap on a held step's locked column: its lock end mode cycles (true = changed)
    // The held steps' locks of the parameter column n0 shows: how many there are; `clear` takes them off, one undo step.
    int heldLocks(int n0, bool clear);
    void resetColumn(int n0);
    bool shiftTapHeld() const noexcept; // a SHIFT + tap on a column is under the finger
    void finishShiftTap();
    void activateRail(int index, float x = -1, float y = -1);
    bool railAvailable(int index) const noexcept;
    bool railFocusable(int index) const noexcept;
    RectF railRect(int index) const noexcept;
    void turnSelector(hal::ControlEvent, UiContext&);
    int moveRailFocus(int detents);
    bool toggleRailFocus();
    bool jumpKey(hal::Control);
    void openTake();
    void contextAction(ContextBar::Item);
    void handleTouch(const hal::ControlEvent&, UiContext&);
    void drawMidiMap(DrawList&, const UiContext&) const;
    bool mapColumn(int column);
    void releaseButton(float x, float y);
    void interruptAnimations() noexcept;
    UiContext context(const tokens::Palette&, double nowMs);

    const ScreenRegistry& screens_;
    const BodyRegistry& bodies_;
    const PopupRegistry* popups_;
    ParamSource* values_;
    TextMeasure measure_;
    TextMeasure classicMeasure_, noirMeasure_, cloudPopMeasure_;
    std::function<void(const std::string&)> log_;
    std::function<bool(const UiCommand&)> commands_;
    std::function<const void*(std::string_view)> views_;
    Navigator nav_;
    UiState state_{};
    EngineFeeds feeds_{};
    FocusState focus_{};

    StatusRow statusRow_{};
    ContextBar contextBar_{};
    std::uint16_t quickScope_ = 0;
    std::array<FixedText<24>, base::kKnobs> quickLabels_ {};
    std::array<ColumnSpec, base::kKnobs> quickSpecs_ {};
    KnobStrip strip_{};
    std::vector<RailItem> rail_;
    std::unique_ptr<Widget> body_, meter_;
    RailOwner* railOwner_ = nullptr;
    StripOwner* stripOwner_ = nullptr;
    LeaveGuard* leaveGuard_ = nullptr;
    PresetOwner* presetOwner_ = nullptr;
    SelectionKeeper* selectionKeeper_ = nullptr;
    PresetInfo presetInfo_{};                // the card's slot, read every frame
    std::string presetCaption_, presetName_; // what the card's views point at

    std::uint32_t seenChanges_ = 0;
    double refreshMs_ = 0.0;
    double nowMs_ = 0, screenSinceMs_ = -1e9, pressedAtMs_ = -1e9;
    static constexpr auto kNoTextWake = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t trackTextStep_ = 0, trackTextLastTick_ = 0, trackTextWakeStep_ = kNoTextWake;
    unsigned trackTextHoldSteps_ = 0;
    int trackTextTravelPixels_ = 0;
    std::uint64_t popupTextWakeStep_ = kNoTextWake; // UiContext::popupTextWake, in display steps
    float textScale_ = 0.625f;
    bool animateTrackText_ = false, restartTrackText_ = true;
    bool changedSinceFrame_ = true;

    const StripSpec* stripOverride_ = nullptr;
    const void* boundSource_ = nullptr;
    bool boundShiftPage_ = false;
    std::uint8_t boundShiftFine_ = 0; // StripSpec::shiftFine of the bound SHIFT page
    std::array<const ColumnSpec*, base::kKnobs> bound_ {};
    std::array<std::string_view, base::kKnobs> boundKey_ {};
    std::array<std::array<char, 24>, base::kKnobs> envelopeTimeText_ {};
    // The strip binds a column with a live value (ParamSource::liveOf), and the live serial it was built at: only
    // then does a change of the engine's live values redraw.
    bool stripLive_ = false;
    std::uint32_t drawnLiveSerial_ = 0;
    std::uint32_t stripLiveSerial() const;
    std::array<double, base::kKnobs> touchedMs_ {};
    std::uint8_t groupMask_ = 0;
    FixedText<48> tab_{}, tabShown_{};
    FixedText<8> sceneText_{}, patternText_{};
    FixedText<40> muteModeText_{};
    int copySource_ = 0, copyDestination_ = 0;
    std::function<DspLoad()> dspLoad_;
    bool dspShown_ = false; // the readout was on at the last frame (a new window starts when it turns on)
    double dspSampledMs_ = -1e18;
    DspLoad dsp_{};
    bool dspHigh_ = false; // the last window's load was high, or the device had an xrun in it
    FixedText<8> dspText_{}; // "37%", the status row's readout
    std::array<std::array<char, 32>, layout::railCompactMax> railText_{};
    TouchStripView drawnStrip_{};
    TouchStripView touchStrip() const;
    UiState::PadMuteView drawnPadMuteView_ = UiState::PadMuteView::None;
    bool drawnMidiIn_ = false, drawnMidiOut_ = false; // its IN and OUT, lit
    FixedText<12> drawnWallClock_ {};
    FixedText<12> drawnCpuTemp_ {}; // the status row's CPU TEMP as last drawn (UiState::cpuTemp changes outside input)
    FixedText<8> drawnRam_ {};      // and its RAM USAGE (UiState::ram)
    WaveStyle waveStyle_ = WaveStyle::Standard; // WAVEFORM STYLE (ui.waveStyle), read once per frame into UiContext
    bool scrollNames_ = true;                    // SCROLL NAMES (ui.scrollNames), likewise
    bool touchOnRelease_ = false;                // TOUCH BUTTON RESPONSE ON RELEASE (ui.touchRelease), likewise
    // A header or rail button held by a touch while TOUCH BUTTON RESPONSE is ON RELEASE (UiContext::touchOnRelease):
    // it shows pressed and acts on the lift inside it, with SHIFT as it was at the touch. A lift elsewhere, a screen
    // change or a popup taking a touch meanwhile cancels it.
    struct HeldButton
    {
        enum class Kind : std::uint8_t
        {
            None,
            Context,
            Rail
        } kind = Kind::None;
        int index = -1;            // ContextBar::Item or the rail index
        float x = 0, y = 0;        // where the touch landed (a rail owner's action reads it)
        std::uint32_t changes = 0; // the navigator's change count at the touch
        bool shift = false;
    } heldButton_{};

    enum class TouchOwner : std::uint8_t
    {
        None,
        Frame,
        Strip,
        Body
    } touchOwner_ = TouchOwner::None;
    int dragColumn_ = -1, touchDrags_ = 0;
    float dragY_ = 0, touchX_ = 0, touchY_ = 0;
    double touchDownMs_ = 0;
    // The touch on a column is no tap: it turned the knob or swiped across. A SHIFT touch: it left the tap's reach, the
    // column's encoder turned under it, or the step whose lock it was on was let go of.
    bool stripDragged_ = false;
    bool stripShiftTap_ = false; // SHIFT was already held when the column touch started
    bool stripLockTap_ = false; // a SHIFT touch that landed on a held step's lock: its tap clears the lock
    int stripTouchQuickSource_ = 0;
    std::uint16_t stripTouchScope_ = 0;
    UiCommand stripTap_{};
    // A popup changed the screen on a touch's down (CREATE NEW goes HOME): until the next frame draws that screen, a
    // new touch (a second tap queued while CREATE NEW saved, a bounce of the same tap) was aimed at the popup and is
    // ignored, down, drags and lift.
    bool unseenScreen_ = false, swallowingTouch_ = false;

    std::vector<std::unique_ptr<PopupWidget>> stack_;   // bottom → top; the toast is kept apart
    std::vector<std::unique_ptr<PopupWidget>> closing_; // closed, still fading out (motion.base, UID-065)
    std::unique_ptr<Toast> toast_;
    bool popupStrip_ = false; // the strip is bound to a popup's bindings (not the screen's)
    struct Caution
    {
        std::string_view id, text;
    };
    std::array<Caution, 8> cautions_{};
    std::size_t cautionCount_ = 0;
    FixedText<8> moreText_{};
};
} // namespace gui
