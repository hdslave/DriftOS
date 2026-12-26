// What a screen body sees of the application (plan §12.2; v1 ShellApi + ParamAccess + WidgetArgs). Bodies are the
// feature-level components: they get the host (navigation, selection, the strip, notifications), the view state
// (UiState), the feeds and the parameter source; widgets below them get plain models only.
//
// ParamSource: every value a strip column, rail toggle or body reads and writes, by parameter key. `scope` is
// UiState::trackScope(track) (scene in bits 4–7, track in bits 0–3); a scene or project parameter ignores the bits it
// does not use. The app implements it over the model, the parameter catalogue, the effect descriptors and the
// settings; tests use a table.
#pragma once

#include "base/StepMask.h"

#include "gui/core/ColumnSpec.h"
#include "gui/core/MidiMap.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"

#include <bit>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gui
{
struct UiState;
class EngineFeeds;
class Progress;
class Toast;

class ParamSource
{
public:
    virtual ~ParamSource() = default;
    virtual const ColumnSpec* spec(std::string_view key) const = 0; // null: unknown here
    virtual float get(std::string_view key, std::uint16_t scope) const = 0;
    virtual bool stockEnvelopeTiming(std::uint16_t) const noexcept { return false; }
    virtual void set(std::string_view key, std::uint16_t scope, float value) = 0;
    virtual bool reset(std::string_view key, std::uint16_t scope)
    {
        const auto* column = spec(key);
        if (column == nullptr || ! column->defaultValue)
            return false;
        set(key, scope, *column->defaultValue);
        return true;
    }
    // Shared monotonic nonzero gesture ID namespace for multi-axis continuous touch drags.
    static std::uint64_t nextGesture() noexcept
    {
        static std::uint64_t next = 0; // rt-ok: message-thread monotonic gesture id
        return ++next;
    }
    struct ParamEdit
    {
        std::string_view key;
        float value = 0.0f;
    };
    // Writes one or more parameters at `scope` as a single coalescing edit; a nonzero `gesture` merges subsequent
    // ticks of the same continuous touch gesture into one undo step even across axes.
    virtual void setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture = 0)
    {
        (void) gesture;
        for (const auto& e : edits)
            set(e.key, scope, e.value);
    }
    // The lock at pattern step `step` (1–128) on the scope's track: false = no lock.
    virtual bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
    {
        (void) key, (void) scope, (void) step, (void) value;
        return false;
    }
    virtual void setLock(std::string_view key, std::uint16_t scope, int step, float value)
    {
        (void) key, (void) scope, (void) step, (void) value;
    }
    struct LockEdit
    {
        std::string_view key;
        int step = 0; // 1–128
        float value = 0.0f;
        bool automation = false; // AUTOMATION can add PARAM steps for track-wide controls
    };
    // Writes one or more step locks at `scope` as a single coalescing edit; a nonzero `gesture` merges subsequent
    // ticks of the same continuous touch gesture into one undo step even across axes.
    virtual void setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture = 0)
    {
        (void) gesture;
        for (const auto& e : edits)
            setLock(e.key, scope, e.step, e.value);
    }
    // Takes the locks of `key` off the steps of `steps` (bit s − 1 = step s) as one undo step and returns how many there
    // were; `apply` false only counts them. The locks that make up a step's notes stay (domain::stepNoteLock): 0.
    virtual int clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply = true)
    {
        (void) key, (void) scope, (void) steps, (void) apply;
        return 0;
    }
    // Apply an encoder turn to each held step, starting from its own lock or the track value.
    void turnStepLocks(std::string_view key, std::uint16_t scope, base::StepMask heldSteps, const ColumnSpec&,
                       int detents, bool fine);
    // Lock end modes (model/LockEnds.h: kLockStep, kLockLatch, kLockRing): the mode of the lock at `step` (−1 = no
    // lock), the modes the key's locks can take (bit m = mode m; 0 = the key has none) and a change of one lock's mode.
    static constexpr int kLockStep = 0, kLockLatch = 1, kLockRing = 2;
    virtual int lockEndOf(std::string_view key, std::uint16_t scope, int step) const
    {
        (void) key, (void) scope, (void) step;
        return -1;
    }
    virtual unsigned lockEnds(std::string_view key) const
    {
        (void) key;
        return 0;
    }
    virtual void setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode)
    {
        (void) key, (void) scope, (void) step, (void) mode;
    }
    // The locks at the steps of `steps` (bit s − 1 = step s) take `mode` as one edit (one undo step).
    virtual void setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode)
    {
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (steps[s])
                setLockEnd(key, scope, s + 1, mode);
    }
    // Every held step that has a lock of `key` takes the mode after the first one's: false = nothing changed.
    bool cycleLockEnd(std::string_view key, std::uint16_t scope, base::StepMask heldSteps);
    // A column greyed by a rule of the current values (v1 ColumnRules: e.g. LOOP while TRIGGER MODE is GATE).
    virtual bool columnDisabled(std::string_view key, std::uint16_t scope) const
    {
        (void) key, (void) scope;
        return false;
    }
    // An enum's label (rail options, tile badges); empty when the value has none.
    std::string_view label(std::string_view key, std::uint16_t scope, char* buf, int size) const;
    // The value the engine applies now to the parameter behind `key` (moved off the set value by a modulation, a step
    // lock or a motion lane: the live marks of gui/widgets/LiveMarks.h): true = the engine reports it (it may equal
    // get()), false = not a live parameter here.
    // liveSerial() changes whenever a live value may have changed (a widget showing one redraws); 0 = none here.
    virtual bool liveOf(std::string_view key, std::uint16_t scope, float& value) const
    {
        (void) key, (void) scope, (void) value;
        return false;
    }
    virtual std::uint32_t liveSerial() const { return 0; }
    // The same for one key: it changes whenever that key's live value may have changed (a screen that shows a few keys
    // redraws for those only). A source that cannot tell its keys apart counts every change (the default).
    virtual std::uint32_t liveSerialOf(std::string_view key) const
    {
        (void) key;
        return liveSerial();
    }
    // The same for one key at one scope: it changes whenever that key's live value there may have changed (HOME's
    // strip redraws for the selected track's only). A source that cannot tell scopes apart counts the key's (default).
    virtual std::uint32_t liveSerialAt(std::string_view key, std::uint16_t scope) const
    {
        (void) scope;
        return liveSerialOf(key);
    }
    // MOTION RECORD (the M badges): the lane key `key` records into on the scope's track (the catalogue key, an FX
    // knob's fx1.p3 …), empty = none; and the recorded lane under it in the current pattern: its index in the track's
    // lanes (UiCommand motion.open's b), -1 = none, with `mark` = 1 ON, 2 OFF, 3 a move records it now, 4 taken over.
    virtual std::string_view motionKey(std::string_view key, std::uint16_t scope) const
    {
        (void) key, (void) scope;
        return {};
    }
    virtual int motionLane(std::string_view key, std::uint16_t scope, int& mark) const
    {
        (void) key, (void) scope, (void) mark;
        return -1;
    }
};

// An edit a screen asks the application for that is not a parameter value (v1 called the model's commands directly):
// the app's domain layer applies it to the model and reports refusals with a toast. Ids are the domain's command keys
// (e.g. "track.exchange": a = scene 0–15, b / c = the tracks 0–15).
struct UiCommand
{
    std::string_view id;
    int a = 0, b = 0, c = 0;
};

class ScreenHost
{
public:
    virtual ~ScreenHost() = default;
    virtual bool open(std::string_view id) = 0;
    virtual void back() = 0;
    virtual void home() = 0;
    virtual void selectTrack(int track1Based) = 0;
    virtual void bindStrip(const StripSpec*) = 0; // null = the screen's own strip
    virtual void showToast(std::string_view text) = 0;
    MidiMap* midiMap = nullptr; // owned by the application
    bool mapParameter(std::string_view key, std::uint16_t scope, std::string_view label = {})
    {
        if (! midiMap || ! midiMap->active())
            return false;
        midiMap->tap(key, scope, label);
        return true;
    }
    virtual void dragColumn(int column0) = 0; // the running touch turns the column (UID-163)
    virtual bool command(const UiCommand&) = 0; // false: no domain to take it (tests, or unknown)
    // Read-only data a screen shows that is not a parameter value (scene lists, arranger rows, file lists, effect
    // slots): a plain struct the domain / viewmodel layer keeps current, named by the screen that reads it (the
    // struct is declared next to the screen, gui/screens/<screen>/<Name>View.h). Null: none (the screen shows its
    // empty state). Use viewAs<T>(name).
    virtual const void* view(std::string_view name) const = 0;
    template <class T> const T* viewAs(std::string_view name) const { return static_cast<const T*>(view(name)); }
    virtual UiState& state() = 0;
    virtual const EngineFeeds& feeds() const = 0;
    virtual ParamSource& values() = 0;
    virtual const ScreenSpec& current() const = 0;
    virtual bool popupOpen() const { return false; }

    // Popups and feedback (v1 ShellApi; popups-and-feedback.md). open(id) also presents a registered popup. The
    // defaults show nothing (a host without a popup stack); the Shell implements them.
    virtual void restartTextScroll() {}
    virtual void requestRedraw() {} // asynchronous view data changed on the message thread
    virtual void showList(ListRequest) {}
    // Open the parameter's custom picker, or a list of its enum values, for the current track scope.
    virtual void showOptionList(std::string_view key) { open(key); }
    virtual void showSetting(SettingRequest) {}
    virtual void showGrid(GridRequest) {}
    virtual void showMessage(MessageRequest) {}
    virtual void showDialog(DialogRequest) {}
    virtual Progress* showProgress(ProgressRequest) { return nullptr; } // valid until it closes (done() / cancel)
    virtual Toast* showToast(ToastRequest) { return nullptr; }          // replaces the current toast
    // Pushes a popup widget the screen built itself, with the scrim, strip rebinding and input routing of the
    // built-in ones. Returns it (valid until it closes) or null when the nesting depth refuses it (UID-914).
    virtual PopupWidget* showPopup(std::unique_ptr<PopupWidget> popup)
    {
        (void) popup;
        return nullptr;
    }
    // Persistent caution chips in the status row (UI-299, UID-909): one per cause id; `text` must outlive it.
    virtual void setCaution(std::string_view id, std::string_view text) { (void) id, (void) text; }
    virtual void clearCaution(std::string_view id) { (void) id; }
};

struct BodyArgs
{
    RectF bounds {};          // canvas lpx, the template's content (or meter) rect
    std::string_view binds {}; // the meter's bus ("master", "send")
    ScreenHost* host = nullptr;
};
using BodyFactory = std::unique_ptr<Widget> (*)(const ScreenSpec&, const BodyArgs&);

class BodyRegistry
{
public:
    void add(std::string_view name, BodyFactory f) { entries_.push_back({name, f}); }
    BodyFactory find(std::string_view name) const noexcept
    {
        for (const auto& e : entries_)
            if (e.name == name)
                return e.create;
        return nullptr;
    }

private:
    struct Entry
    {
        std::string_view name;
        BodyFactory create;
    };
    std::vector<Entry> entries_;
};
} // namespace gui
