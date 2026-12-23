// What SLICE's three pages share (SetSliceScreen.cpp): the track's slices as one View, the place the user is at, the
// slice that sounds, and how a key looks. A page lists its keys (id, rectangle, when it acts) and draws them; the
// screen finds the key under the finger, says why a disabled one does nothing, repeats and releases. What is no key (a
// waveform) the page follows itself.
#pragma once

#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/core/Widget.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <string_view>

namespace gui::screens::slice
{
enum class Shows : std::uint8_t { Slices, NoSample, Missing, Loading, OtherTrack };

struct View
{
    int track = 0; // 0-based
    Shows shows = Shows::NoSample;
    SampleView sample {};
    std::int64_t frames = 0;
    double rate = 44100;
    const SliceView* slices = nullptr; // set while `shows` is Slices
    std::uint64_t scene = 0;           // SliceView::scene
    std::span<const std::int64_t> starts {};
    int selected = 0;
    std::uint64_t silent = 0; // 2000 MODE: bit k = slice k is too short to sound

    int count() const noexcept { return static_cast<int>(starts.size()); }
    std::int64_t start(int k) const noexcept { return starts[static_cast<std::size_t>(k)]; }
    std::int64_t end(int k) const noexcept { return k + 1 < count() ? start(k + 1) : frames; }
    int sliceAt(std::int64_t frame) const noexcept;
    int bank() const noexcept { return slices != nullptr ? slices->area * slices->areaStride : 0; } // pad 1's slice
    bool reversed(int k) const noexcept { return ((slices->reversed >> k) & 1u) != 0; }
    int pitch(int k) const noexcept { return slices->pitchCents[static_cast<std::size_t>(k)]; }
    int level(int k) const noexcept { return slices->levelTenths[static_cast<std::size_t>(k)]; }
};

constexpr int kStretchResample = 1, kStretchWave = 4; // "playback.stretch"

// The slice that sounds: under a finger until it lifts, or for a moment after a change.
class Sound
{
public:
    static constexpr double kPaceMs = 200, kHearMs = 2000; // changes in a row are heard this often; how long at most
    void press(ScreenHost&, const View&, int slice);       // sounds until release()
    void strike(ScreenHost&, const View&, double nowMs);   // the selected slice, for a moment
    void changed(double nowMs) noexcept { wantMs_ = std::max(nowMs, heardMs_ + kPaceMs); }
    void release(ScreenHost&);
    void tick(ScreenHost&, const View&, bool listen, double nowMs);
    bool due(double nowMs) const noexcept { return (wantMs_ >= 0 && nowMs >= wantMs_) || (untilMs_ >= 0 && nowMs >= untilMs_); }

private:
    bool sounding_ = false;
    double wantMs_ = -1, untilMs_ = -1, heardMs_ = -kPaceMs; // -1 = nothing to do
};

class Desk
{
public:
    explicit Desk(ScreenHost& h) noexcept : host(h) {}

    ScreenHost& host;
    Sound sound;

    SlicePlace& place() const noexcept
    {
        return host.state().slicePlaces[static_cast<std::size_t>((host.state().selectedTrack - 1) & (base::kTracks - 1))];
    }
    View view() const;
    void followPads() const; // a pad hit in SLICE mode selects its slice
    // The slice the page works on. The pads play the sixteen around it.
    void select(const View&, int slice, std::int64_t line = -1) const;
    void nextBank(const View&) const;
    bool zeroSnap() const;
    int stretch() const; // the track's TIME STRETCH: a "playback.stretch" value
    bool edit(std::string_view command, const View& v, int value = 0) const
    {
        return host.command({command, v.track, v.selected, value});
    }
};

// For a question about the slices: true while the scene is still the one it was asked in, else it says so.
std::function<bool()> sameScene(ScreenHost&);

// When a key acts. Lift: on release over the key, for what takes something away, writes a file or opens a popup.
enum class Press : std::uint8_t { Touch, Repeat, Hold, Lift };

enum Id : int // one list, so a key is itself on every page
{
    kSoundTab, kCutsTab, kCopyTab, kListen, kZeroSnap, kPads, kPlay, kUndo, kLoad, kRecord,
    kPrevious, kNext, kReverse, kPitchDown, kPitchUp, kLevelDown, kLevelUp, kReset, kToAll,
    kZoomOut, kZoomIn, kCutHere, kTapToCut, kJoin, kGrid, kAuto,
    kOneSlice, kAndUp, kSaveOne, kSaveAll, kOpenInChop,
    kFirstSliceKey = 100, // … + 0–15: the slices of the bank shown
    kFirstPad = 200       // … + 0–15: COPY / SAVE's pads
};

struct Key
{
    int id;
    RectF r;
    Press press = Press::Lift;
};

class Keys
{
public:
    void add(int id, RectF r, Press press = Press::Lift) noexcept
    {
        if (n_ < at_.size())
            at_[n_++] = {id, r, press};
    }
    std::span<const Key> all() const& noexcept { return {at_.data(), n_}; }
    std::span<const Key> all() const&& = delete; // it would outlive the list

private:
    std::array<Key, 40> at_ {};
    std::size_t n_ = 0;
};

class Page
{
public:
    explicit Page(Desk& d) noexcept : desk(d) {}
    virtual ~Page() = default;
    virtual void keys(const View&, Keys&) const = 0;
    // Why the key does nothing now, null = it works.
    virtual const char* refusal(int id, const View&) const = 0;
    virtual void act(int id, const View&, double nowMs) = 0;
    virtual void draw(DrawList&, const UiContext&, const View&, int pressed) const = 0; // pressed: the key held, -1 none
    // A touch on no key: true = the page follows it until up() or cancel().
    virtual bool down(float x, float y, double nowMs, const View&) = 0;
    virtual void drag(float, float, double, const View&) {}
    virtual void up(double, const View&) {}
    virtual void cancel() {}
    virtual void frame() {} // before each drawing
    virtual bool moving() const { return false; } // it needs the next frame

protected:
    Desk& desk;
};

// ---- drawing ----
struct KeyLook
{
    std::string_view label, hint {}, hint2 {};
    bool pressed = false, disabled = false, primary = false;
    int lamp = -1; // a toggle: 0 off, 1 on
};
void drawKey(DrawList&, const UiContext&, RectF, const KeyLook&);
// `text` centred at (cx, cy), in the largest of `styles` that fits `room`, shortened in the last one.
void drawFitted(DrawList&, const UiContext&, float cx, float cy, float room, std::initializer_list<TextStyleId> styles,
                std::uint32_t ink, std::string_view text);

// The choice of one in a row: the page tabs, and SLICE 5 | 5 AND UP.
void drawChoice(DrawList&, const UiContext&, RectF, std::span<const std::string_view> items, int selected, bool disabled);

// The waveform of SOUND, CUTS and AUTO SLICE: the selected slice's band (selected -1 = none), the shape, a line per cut,
// the slices' numbers where there is room (the selected one's at `numberY`) and the playhead.
WaveformModel waveModel(const Desk&, const View&);
void drawWave(DrawList&, const UiContext&, RectF, const WaveformModel&, const View&, float numberY);
constexpr RectF plotOf(RectF wave) noexcept { return {wave.x + 8, wave.y, wave.w - 16, wave.h}; }

constexpr int kBank = base::kPads; // the slices the pads play at a time

// CUTS also moves cuts for the strip's knobs.
class CutsPage : public Page
{
public:
    using Page::Page;
    virtual std::int64_t line(const View&) const = 0; // the green line's frame
    virtual void turnLine(const View&, int detents, bool fine) = 0;
    virtual void turnCut(const View&, bool end, int detents, bool fine) = 0; // the slice's START or END
    virtual void zoom(const View&, double steps) = 0;                        // the selector
    virtual std::int64_t coarseStep(const View&) const = 0;
    virtual std::int64_t cutFrame(const View&, bool end) const = 0; // with the cut under the finger where it is now
};
std::unique_ptr<Page> soundPage(Desk&);
std::unique_ptr<CutsPage> cutsPage(Desk&);
std::unique_ptr<Page> copyPage(Desk&);

using ShortText = FixedText<24>;
ShortText pitchText(int cents);  // "+3", "-0.25"
ShortText levelText(int tenths); // "-6.0 dB"
} // namespace gui::screens::slice
