// GENERATE: eight flat tabs over one constant frame. The wheel with its ROUTE, the step strip and the top row stay
// where they are; a tab only changes the panel on the right and its knobs. Knobs 5 and 6 are WOGGLE and RATE. FEEL and
// JAM have MORPH and KIT STYLE there while the kit has a style, BEAT has the kit's own six and NOTES the part's.
//   RHYTHM  where the hits fall: the rhythm library by region, the four parts, HITS / LENGTH / ROTATE
//   MOTION  what moves them: FIXED / REACT / EVOLVE, the woggle scope, its destinations and clock
//   BEAT    what the whole kit plays: its style, two of the style's beats and MORPH between them, MY PARTS
//   FEEL    how they are played: activity and pocket, groove, rolls, pinned steps
//   KIT     this track's role and the track it listens to, or DRUM MACHINE: all eight drums on the notes of one
//           instrument, and the one the wheel and the steps show
//   NOTES   the melodic parts: this track as the kit's BASS, LEAD, CHORDS or TECHNO, the key and the chords they
//           share, the notes this one plays and how it plays them
//   TRACKS  all tracks: mute, select, steps and chance (the full width, without the wheel)
//   JAM     the four-bar phrase, FILL, CATCH BAR and the held gestures
// The selector stops at every control in use (stops()): a push presses it or takes hold of its value.
#include "gui/screens/sequence/GenerateView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/PianoRoll.h"
#include "params/GenCellPreview.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <span>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr float kTwoPi = 6.283185307179586f;
constexpr float kHalfPi = 1.5707963267948966f;

// Every row lies on the panel's own pixels, so its keys are equally tall and their titles can stand in the middle. The
// page runs from 7 pixels below the context bar to 4 above the knob strip's name. Every key shares its painted bounds
// with the touch handler.
constexpr float kPx = 1.6f; // lpx of one of the SP-16's pixels
constexpr RectF inRow(float x, int top, float width, int height) noexcept
{
    return {x, kPx * static_cast<float>(top), width, kPx * static_cast<float>(height)};
}
constexpr RectF topKey(int left, int width) noexcept
{
    return inRow(kPx * static_cast<float>(left), 92, kPx * static_cast<float>(width), 37);
}
// The selector's frame around a group of keys, from its first to its last.
inline RectF around(RectF first, RectF last) noexcept
{
    constexpr float kOut = 2 * kPx;
    return {first.x - kOut, first.y - kOut, last.right() - first.x + 2 * kOut, last.bottom() - first.y + 2 * kOut};
}
// The middle of a caption over a key.
constexpr float over(RectF r) noexcept
{
    return r.y - kPx * 8.5f;
}
constexpr RectF kActiveBtn = topKey(10, 82);
// The rhythm badge: a green lit loop when the same hits repeat, a colour-shifting die when they can change. A tap says
// what can change them.
constexpr RectF kRhythmBadge = topKey(97, 35);
constexpr int kTabPx = 57;
constexpr RectF kTabBar = topKey(137, 8 * kTabPx);
constexpr RectF kWriteBtn = topKey(598, 112);
constexpr RectF kStepBtn = topKey(715, 75);
constexpr float kTopMid = kActiveBtn.y + kActiveBtn.h * 0.5f;

enum Tab
{
    Rhythm,
    Motion,
    Beat,
    Feel,
    Kit,
    Notes,
    Tracks,
    Jam
};
constexpr std::string_view kTabNames[] = {"RHYTHM", "MOTION", "BEAT", "FEEL", "KIT", "NOTES", "TRACKS", "JAM"};
constexpr int kTabCount = static_cast<int>(std::size(kTabNames));
static_assert(kTabCount == 8); // kTabBar's width
constexpr float kTabW = kPx * kTabPx;

// The constant left panel: ROUTE over the wheel.
constexpr RectF kWheelPanel = inRow(16, 134, 360, 207);
constexpr RectF kRouteSeg = inRow(24, 138, 344, 31);
constexpr float kWheelNames = kPx * 332.5f; // the middle of the names under the wheel
constexpr float kWheelCx = 196, kWheelCy = kPx * 253, kWheelOuterR = 112, kWheelInnerR = 76, kWheelHubR = 36;
constexpr RectF kPage = inRow(384, 134, 880, 207); // the tab's own panel: its keys stand in the rows 139 to 336

// RHYTHM
constexpr RectF rhythmTile(int i) noexcept
{
    return inRow(394 + 144.0f * static_cast<float>(i % 4), 139 + 41 * (i / 4), 138, 37);
}
constexpr RectF partRowRect(int i) noexcept
{
    return inRow(976, 139 + 41 * i, 278, 37);
}
constexpr RectF kLibraryPage = inRow(394, 304, 138, 32); // names the region on show and opens the index of all of them
constexpr RectF regionTile(int i) noexcept
{
    return inRow(394 + 144.0f * static_cast<float>(i % 4), 139 + 82 * (i / 4), 138, 78);
}
constexpr RectF stepperRect(int i) noexcept
{
    return inRow(540 + 240.0f * static_cast<float>(i), 304, 234, 32);
}
constexpr RectF adjustButton(int i, int side) noexcept
{
    const auto r = stepperRect(i);
    return {r.x + 170.0f * static_cast<float>(side), r.y, 64, r.h};
}
constexpr std::string_view kAdjustKeys[] = {"seq.gen.hits", "seq.gen.length", "seq.gen.rotate"};
constexpr std::string_view kAdjustNames[] = {"HITS", "LENGTH", "ROTATE"};

// MOTION
constexpr RectF kModeSeg = inRow(394, 139, 396, 31);
constexpr RectF kClearMotion = inRow(1134, 139, 120, 31);
constexpr std::string_view kModeNames[] = {"FIXED", "REACT", "EVOLVE"};
constexpr std::string_view kModeHints[] = {"One bar, ignores the kit", "Phrase, answers the kit",
                                           "Phrase, WOGGLE moves the hits"};
constexpr RectF kScope = inRow(394, 175, 520, 95);
// A destination per row beside the scope: the jack at the left switches it, the bar sets its depth.
constexpr int kJacks = 3;
constexpr RectF jackRect(int i) noexcept
{
    return inRow(926, 175 + 33 * i, 328, 29);
}
constexpr float kJackW = 122;
constexpr std::string_view kJackKeys[kJacks] = {"seq.gen.toHits", "seq.gen.toRotate", "seq.gen.toVel"};
constexpr std::string_view kDepthKeys[kJacks] = {"seq.gen.hitDepth", "seq.gen.turnDepth", "seq.gen.velDepth"};
constexpr std::string_view kJackNames[kJacks] = {"HITS", "ROTATE", "VEL"};
constexpr RectF kWoggleBar = inRow(394, 275, 520, 29), kDriftBar = inRow(394, 307, 520, 29);
constexpr RectF kInputKey = inRow(926, 275, 160, 29), kClockKey = inRow(1094, 275, 160, 29);
constexpr RectF seedButton(int side) noexcept
{
    return inRow(926 + 264.0f * static_cast<float>(side), 307, 64, 29);
}
constexpr int kSeeds = 17; // LINK, then S01-S16
constexpr std::string_view kInputNames[2] = {"WOGGLED", "STEPPED"};
constexpr const char* kRateNames[] = {"1/16", "1/8", "1/4", "1 BAR", "2 BARS", "4 BARS"};

// BEAT
constexpr int kStyleRow = 6;
constexpr RectF kStyleSegs[] = {inRow(394, 152, 560, 29), inRow(394, 184, 560, 29)};
constexpr std::string_view kStyleHints[] = {
    "STEADY AND STRAIGHT", "OPEN HAT ANSWERS",    "STRAIGHT AND PUSHING", "SWUNG",
    "BEHIND THE BEAT",     "BACKBEAT ON THREE",   "AROUND YOUR RHYTHM",   "HARD, IN TRIPLETS",
    "ROLLING IN TWO",      "LATIN KICK AND BELL", "ONE DRUM AT A TIME",   "A MACHINE FOR BREAKERS"};
constexpr int kStyles = static_cast<int>(std::size(kStyleHints)); // the labels come from seq.gen.style
constexpr int kOriginal = 0;                                      // it leaves GROOVE out
static_assert(kStyles == kStyleRow * static_cast<int>(std::size(kStyleSegs)));
constexpr int kBeats = GenerateControls::kBeats, kBeatPicks = GenerateControls::kBeatPicks;
constexpr RectF beatTile(int i) noexcept
{
    return inRow(394 + 158.0f * static_cast<float>(i % 3), 218 + 40 * (i / 3), 150, 36);
}
constexpr RectF kSeedKey = inRow(868, 218, 86, 76); // a whole new beat for the kit
constexpr RectF kMorphBar = inRow(394, 299, 560, 37);
// The four sections at the right of BEAT and FEEL: a caption over a row of choices.
constexpr RectF sideRow(int i) noexcept
{
    return inRow(966, 152 + 51 * i, 288, 31);
}
constexpr RectF kDeckSeg = sideRow(0), kTravelSeg = sideRow(1), kPartSeg = sideRow(2), kMineSeg = sideRow(3);
constexpr std::string_view kDeckNames[] = {"BEAT A", "BEAT B"};
constexpr std::string_view kTravelNames[] = {"OFF", "4", "8", "16", "32"};
constexpr std::string_view kPartNames[] = {"WHOLE KIT", "THIS PART"};
constexpr std::string_view kOffOnNames[] = {"OFF", "ON"};

// FEEL
constexpr RectF kPad = inRow(394, 152, 560, 184); // across: pocket, up: activity. A touch can reach its centre
constexpr float kPadInset = 16;
constexpr int kPocketMs = 24;
constexpr RectF kGrooveSeg = sideRow(0), kRollSeg = sideRow(1), kCountSeg = sideRow(2), kClearPins = sideRow(3);
constexpr std::string_view kQuarterNames[] = {"0", "25", "50", "75", "100"};
constexpr std::string_view kCountNames[] = {"1", "2", "3", "4"};

// KIT: OFF, AUTO and the drums, then the parts that play notes.
constexpr int kRoleRow = 7;
constexpr RectF roleTile(int i) noexcept
{
    return inRow(394 + 123.6f * static_cast<float>(i % kRoleRow), 152 + 34 * (i / kRoleRow), 118, 31);
}
constexpr RectF kBeatSeg = inRow(394, 237, 306, 29), kLinkKit = inRow(394, 270, 306, 31),
                kUnlinkKit = inRow(394, 305, 306, 31);
constexpr std::string_view kBeatNames[] = {"ROLE BEAT", "MY RHYTHM"};
constexpr RectF listenTile(int i) noexcept
{
    return inRow(716 + 68.0f * static_cast<float>(i % 8), 237 + 32 * (i / 8), 62, 29);
}
// ... on a track that can play the whole kit, and with DRUM MACHINE on: eight drums, then the selected one's switch and
// note, and whether PERC plays its beat or the library's rhythm.
constexpr RectF kDrumsKey = kUnlinkKit;
constexpr RectF kLinkHalf = inRow(394, 270, 150, 31), kUnlinkHalf = inRow(550, 270, 150, 31);
constexpr RectF linkKey(const GenerateControls& v) noexcept
{
    return v.drumsFit ? kLinkHalf : kLinkKit;
}
constexpr RectF unlinkKey(const GenerateControls& v) noexcept
{
    return v.drumsFit ? kUnlinkHalf : kUnlinkKit;
}
constexpr int kDrums = GenerateControls::kDrums, kDrumRow = kDrums / 2;
constexpr RectF drumTile(int i) noexcept
{
    return inRow(394 + 216.0f * static_cast<float>(i % kDrumRow), 152 + 58 * (i / kDrumRow), 212, 55);
}
constexpr RectF kDrumOnKey = kLinkKit, kDrumNote = inRow(716, 270, 412, 31), kDrumAuto = inRow(1134, 270, 120, 31);
constexpr RectF drumNoteKey(int side) noexcept
{
    return {kDrumNote.x + (kDrumNote.w - 64) * static_cast<float>(side), kDrumNote.y, 64, kDrumNote.h};
}
constexpr RectF kPercSeg = inRow(716, 305, 538, 31);
constexpr std::string_view kPercNames[] = {"PERC: ROLE BEAT", "PERC: MY RHYTHM"};
constexpr std::string_view kDrumNoteKeys[kDrums] = {"seq.gen.drumNote.p1", "seq.gen.drumNote.p2", "seq.gen.drumNote.p3",
                                                    "seq.gen.drumNote.p4", "seq.gen.drumNote.p5", "seq.gen.drumNote.p6",
                                                    "seq.gen.drumNote.p7", "seq.gen.drumNote.p8"};
constexpr RectF kRelationSeg = inRow(716, 303, 362, 33), kResponseBar = inRow(1086, 303, 168, 33);
constexpr std::string_view kRelations[] = {"AUTO", "WITH", "ANSWER", "AVOID"};
constexpr int kAnswer = 2;

// NOTES: the part, the key and the scale over the four chords, the chosen bar's degree and the notes of the bar on
// show. At the right how the part plays them.
constexpr std::string_view kVoiceNames[] = {"OFF", "BASS", "LEAD", "CHORDS", "TECHNO"};
constexpr int kVoices = static_cast<int>(std::size(kVoiceNames)) - 1;
constexpr std::string_view kVoiceHints[kVoices][2] = {{"A SINGLE LOW NOTE", "WITH THE KICK"},
                                                      {"A MELODY", "OVER THE CHORDS"},
                                                      {"A CHORD FOR EACH BAR", "THE OTHERS FOLLOW"},
                                                      {"A PERCUSSIVE RIFF", "BETWEEN THE DRUMS"}};
constexpr RectF kVoiceSeg = inRow(394, 139, 372, 31), kKeyStep = inRow(776, 139, 196, 31),
                kScaleStep = inRow(982, 139, 272, 31);
constexpr int kPhraseBars = GenerateNotesView::kPhraseBars;
constexpr RectF voiceTile(int i) noexcept // while the track has no part yet
{
    return inRow(394 + 217.0f * static_cast<float>(i), 152, 209, 160);
}
constexpr RectF chordTile(int bar) noexcept
{
    return inRow(394 + 141.0f * static_cast<float>(bar), 174, 133, 41);
}
constexpr RectF kDegreeSeg = inRow(394, 219, 556, 29);
constexpr RectF kNoteRoll = inRow(394, 252, 556, 84);
constexpr std::string_view kChordKeys[kPhraseBars] = {"seq.gen.chord.p1", "seq.gen.chord.p2", "seq.gen.chord.p3",
                                                      "seq.gen.chord.p4"};
struct NoteRow
{
    std::string_view key{}, label{};
    bool drag = false; // a level under the finger, else a value between two keys
    bool live = true;
};
struct NoteRows
{
    std::array<NoteRow, 6> all{};
    int count = 0;
    constexpr void add(NoteRow row) noexcept { all[static_cast<std::size_t>(count++)] = row; }
    constexpr const NoteRow& at(int i) const noexcept { return all[static_cast<std::size_t>(i)]; }
    constexpr RectF rect(int i) const noexcept // from the chords down to the end of the notes, however many there are
    {
        const bool full = count == static_cast<int>(all.size());
        const int height = full ? 25 : count == 5 ? 30 : 36, gap = full ? 2 : count == 5 ? 3 : 6;
        return inRow(966, (full ? 175 : 174) + (height + gap) * i, 288, height);
    }
};
constexpr NoteRows noteRows(const GenerateControls& v) noexcept
{
    NoteRows rows;
    rows.add({"seq.gen.line", "LINE"});
    rows.add({"seq.gen.motion", "MOVEMENT", true});
    rows.add({"seq.gen.noteLength", "LENGTH", true});
    rows.add({"seq.gen.octave", "OCTAVE"});
    if (v.kit == GenerateControls::kChords)
        rows.add({"seq.gen.tones", "CHORD SIZE", false, ! v.oneNote});
    if (v.sampled)
        rows.add({"seq.gen.sampleKey", "SAMPLE NOTE"});
    return rows;
}
constexpr RectF stepKey(RectF r, int side) noexcept
{
    constexpr float kWide = 52;
    return {r.x + (r.w - kWide) * static_cast<float>(side), r.y, kWide, r.h};
}

// TRACKS
constexpr float kTrackStepX = 320, kTrackStepW = 51; // a row's steps, then its chance
constexpr float kChanceX = 1140, kChanceW = 116;
constexpr RectF kBankSeg = inRow(16, 134, 212, 35);
constexpr std::string_view kBanks[] = {"1 - 8", "9 - 16"};
constexpr int kBankRows = base::kTracks / 2;
constexpr RectF kitRow(int i) noexcept
{
    return inRow(16, 173 + 28 * i, 1248, 27);
}

// JAM
constexpr std::string_view kShapeNames[] = {"BODY", "ANSWER", "BREAK", "FILL"};
constexpr RectF shapeTile(int bar, int shape) noexcept
{
    return inRow(394 + 106.0f * static_cast<float>(bar), 152 + 37 * shape, 98, 33);
}
constexpr RectF kBalanceBar = inRow(394, 301, 416, 35);
constexpr RectF kFillKey = inRow(826, 139, 211, 38), kCatchKey = inRow(1043, 139, 211, 38);
constexpr RectF kHoldSeg = inRow(826, 181, 428, 31);
constexpr std::string_view kHoldNames[] = {"HOLD", "LATCH"};
constexpr std::string_view kJamNames[] = {"STRIP BACK", "LAY BACK", "TRADE HITS", "TURNAROUND"};
constexpr RectF jamKey(int i) noexcept
{
    return inRow(826 + 217.0f * static_cast<float>(i % 2), 216 + 42 * (i / 2), 211, 38);
}
constexpr RectF kRollStrip = inRow(826, 301, 428, 35);

// A touch bar: its label at the left, the track from x0 to x1, its readout at the right.
struct BarSpan
{
    float x0, x1;
};
constexpr BarSpan barSpan(RectF r) noexcept
{
    return {r.x + 116, r.x + r.w - 76};
}
constexpr BarSpan jackSpan(int i) noexcept
{
    const auto r = jackRect(i);
    return {r.x + kJackW + 6, r.x + r.w - 66};
}
constexpr BarSpan kMorphSpan{kMorphBar.x + 16, kMorphBar.x + kMorphBar.w - 16};
constexpr BarSpan wholeSpan(RectF r) noexcept
{
    return {r.x, r.x + r.w};
}

// Bottom 16-step interaction strip
constexpr RectF kStepPanel = inRow(16, 346, 1248, 50);
constexpr RectF kBarTag = inRow(24, 350, 84, 42);
constexpr float kStepX0 = 114, kStepPitch = 72, kStepW = 64;
constexpr RectF stepCellRect(int n) noexcept
{
    return inRow(kStepX0 + kStepPitch * static_cast<float>(n), 350, kStepW, 42);
}

constexpr std::string_view kRouteLabels[3] = {"PLAY", "GATE", "ADD"};
constexpr std::string_view kPartLabels[4] = {"BODY", "ECHO", "GHOST", "HALF"};
// The selector goes round every control the tab shows: turn to move, SHIFT + turn to jump to the next group. A push
// presses a key, or takes hold of a value: turning then sets it, and a push, BACK or a touch lets go.
struct Stop
{
    enum class Act : std::uint8_t
    {
        Press,
        Set,
        Tabs,
        Library,
        Region,
        Mode,
        Lead,
        Relation,
        Phrase,
        Roll,
        Drum,
        Note,
        Voice
    };
    RectF r{};
    Act act = Act::Press;
    std::string_view key{}; // Set
    int index = 0;          // Set: the track, 0 = the selected one. Phrase: the bar
    int by = 1;             // Set: a detent's move without SHIFT
    float x = 0, y = 0;     // Press: where a finger would land
    int group = 0;
    bool live = true; // the turn passes over a control that does nothing now

    // The same control on another day: a value keeps its name wherever the page has it, a key keeps its place.
    bool is(const Stop& o) const noexcept
    {
        return act == o.act && key == o.key && index == o.index && (act != Act::Press || isAt(o));
    }
    bool isAt(const Stop& o) const noexcept { return r.x == o.r.x && r.y == o.r.y; }
};
constexpr int kStopTabs = 1; // GEN, the tabs, WRITE STEPS and STEP come first on every tab
struct Stops
{
    std::array<Stop, 40> all{};
    int count = 0, group = 0;
    void add(Stop s) noexcept
    {
        s.group = group;
        if (count < static_cast<int>(all.size()))
            all[static_cast<std::size_t>(count++)] = s;
    }
    void press(RectF r, bool live = true) noexcept { pressAt(r, r.x + r.w * 0.5f, live); }
    void pressAt(RectF r, float x, bool live = true) noexcept
    {
        add({.r = r, .x = x, .y = r.y + r.h * 0.5f, .live = live});
    }
    // A key with two halves: a push takes the other one.
    void flip(RectF r, bool second, bool live = true) noexcept
    {
        pressAt(r, r.x + r.w * (second ? 0.25f : 0.75f), live);
    }
    void set(RectF r, std::string_view key, int by = 1, bool live = true, int track = 0) noexcept
    {
        add({.r = r, .act = Stop::Act::Set, .key = key, .index = track, .by = by, .live = live});
    }
    void turn(RectF r, Stop::Act act, bool live = true, int index = 0) noexcept
    {
        add({.r = r, .act = act, .index = index, .live = live});
    }
    const Stop& at(int i) const noexcept { return all[static_cast<std::size_t>(std::clamp(i, 0, count - 1))]; }
};
enum Pressed
{
    PressNone = -1,
    PressActive,
    PressWrite,
    PressBar,
    PressInput,
    PressClock,
    PressClear,
    PressPins,
    PressJack // + the jack's index
};
// What the running touch drags.
enum class Drag
{
    None,
    Wheel,
    Pad,
    Morph,
    Depth, // + dragIndex_: the destination
    Woggle,
    Drift,
    Response,
    Balance,
    Roll,
    Row,   // + dragIndex_: NOTES' row
    Chance // + dragIndex_: the track, 1-based
};

// FREE RATE's readout, from its knob's labels: "FREE 1.00 Hz".
void freeText(char* out, std::size_t size, int freeRate) noexcept
{
    const auto* spec = params::find("seq.gen.freeRate");
    if (spec != nullptr && freeRate >= 0 && static_cast<std::size_t>(freeRate) < spec->enumLabels.size())
    {
        const auto label = spec->enumLabels[static_cast<std::size_t>(freeRate)];
        std::snprintf(out, size, "FREE %.*s", static_cast<int>(label.size()), label.data());
    }
    else
        std::snprintf(out, size, "FREE");
}

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

int styleAt(float x, float y) noexcept
{
    for (int row = 0; row < static_cast<int>(std::size(kStyleSegs)); ++row)
        if (const int column = segmentAt(kStyleSegs[row], kStyleRow, x, y); column >= 0)
            return row * kStyleRow + column;
    return -1;
}

// Draw a smooth stepped line segment using DrawList rectangles (same approach as effects VisualDraw).
void drawLine(DrawList& dl, float x0, float y0, float x1, float y1, float width, std::uint32_t colour)
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float dist = std::max(std::abs(dx), std::abs(dy));
    const int steps = std::clamp(static_cast<int>(std::ceil(dist / 3.0f)), 1, 64);
    const float half = width * 0.5f;
    for (int i = 0; i < steps; ++i)
    {
        const float t0 = static_cast<float>(i) / static_cast<float>(steps);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(steps);
        const float ax = x0 + dx * t0, ay = y0 + dy * t0;
        const float bx = x0 + dx * t1, by = y0 + dy * t1;
        const float lx = std::min(ax, bx) - half;
        const float ly = std::min(ay, by) - half;
        const float w = std::max(std::abs(bx - ax) + width, width);
        const float h = std::max(std::abs(by - ay) + width, width);
        dl.fill({lx, ly, w, h}, colour, half);
    }
}

void drawCircleFill(DrawList& dl, float cx, float cy, float r, std::uint32_t colour)
{
    dl.fill({cx - r, cy - r, 2 * r, 2 * r}, colour, r);
}

void drawCircleStroke(DrawList& dl, float cx, float cy, float r, float width, std::uint32_t colour)
{
    dl.stroke({cx - r, cy - r, 2 * r, 2 * r}, colour, width, r);
}

// The rhythm badge's dice shifts colour through the theme's signal tokens, one shade a step. It moves only while the
// pattern plays, when the screen draws every frame anyway, so it never wakes the shell itself.
constexpr std::uint64_t kRhythmShiftStepMs = 50;
constexpr std::uint64_t kRhythmShiftCycleSteps = 48; // 2.4 s per full turn of the four token colours
std::uint64_t rhythmShiftTick(double nowMs) noexcept
{
    return static_cast<std::uint64_t>(std::max(0.0, nowMs) / static_cast<double>(kRhythmShiftStepMs));
}
std::uint32_t rhythmDiceInk(const tokens::Palette& p, std::uint64_t tick) noexcept
{
    const std::uint32_t stops[] = {p.accent, p.mod, p.warn, p.play};
    constexpr int count = static_cast<int>(std::size(stops));
    const float phase = static_cast<float>(tick % kRhythmShiftCycleSteps) / static_cast<float>(kRhythmShiftCycleSteps) *
                        static_cast<float>(count);
    const int i = static_cast<int>(phase) % count;
    return theme::mix(stops[i], stops[(i + 1) % count], phase - std::floor(phase));
}

void drawPillBar(DrawList& dl, const UiContext& ctx, RectF r, std::span<const std::string_view> items, int selected,
                 std::uint32_t activeInk = 0, bool brightActive = true, bool shut = false)
{
    const auto& p = ctx.palette;
    const int n = static_cast<int>(items.size());
    if (n <= 0)
        return;
    draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
    const float segW = r.w / static_cast<float>(n);
    const std::uint32_t fillSel = shut ? p.surface3 : activeInk != 0 ? activeInk : p.accent;
    for (int i = 0; i < n; ++i)
    {
        const RectF cell{r.x + segW * static_cast<float>(i), r.y, segW, r.h};
        const bool sel = i == selected;
        if (sel)
        {
            const RectF inner{cell.x + 3, cell.y + 3, cell.w - 6, cell.h - 6};
            dl.fill(inner, fillSel, tk::radiusXs);
        }
        else if (i > 0 && i - 1 != selected)
            draw::vline(dl, cell.x, r.y + 8, r.bottom() - 8, p.border);
        const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, items[i], cell.w - 10);
        const std::uint32_t textInk = shut ? p.text3 : sel ? (brightActive ? p.onAccent : p.text1) : p.text2;
        dl.text(cell.x + cell.w * 0.5f, CapMid{cell.y + cell.h * 0.5f}, Align::Centre, style, textInk, items[i]);
    }
}

// One key of a group that keeps a choice. The chosen one is filled in every theme: DRIFTOS only raises a primary key,
// which reads as an action, not as the one of sixteen that is set.
void drawChoice(DrawList& dl, const UiContext& ctx, RectF r, std::string_view label, bool chosen, bool shut = false)
{
    const auto& p = ctx.palette;
    if (! chosen || shut)
        return Button::draw(dl, ctx, r, {label, ButtonStyle::Plain, shut});
    draw::controlFace(dl, p, r, p.accent, tk::radiusS);
    dl.text(r.x + r.w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre, controlLabelStyle(ctx, label, r.w), p.onAccent,
            label);
}

// A label on a plot, on a plate of the plot's own colour, so no line of the plot crosses it.
void plateLabel(DrawList& dl, const UiContext& ctx, float x, float y, Align align, std::uint32_t ink,
                std::string_view label)
{
    const float w = ctx.measure ? ctx.measure(TextStyleId::Label, label) : 0.0f;
    const float left = align == Align::Left ? x : align == Align::Right ? x - w : x - w * 0.5f;
    dl.fill({left - 5, y - 11, w + 10, 22}, ctx.palette.bg, 2);
    dl.text(x, CapMid{y}, align, TextStyleId::Label, ink, label);
}

// Pure Euclidean fallback when the "generate" view isn't attached (standalone GUI / snapshot tests).
bool fallbackEuclid(int hits, int steps, int rotate, int part, int index) noexcept
{
    if (steps < 1)
        return false;
    const int k = std::clamp(hits, 0, steps);
    const auto wrap = [steps](int v) noexcept
    {
        int m = v % steps;
        return m < 0 ? m + steps : m;
    };
    const auto body = [steps](int h, int i) noexcept { return h > 0 && ((i * h) % steps) < h; };
    const int at = wrap(wrap(index) - rotate);
    switch (part & 3)
    {
    case 1:
        return body(k, wrap(at - steps / 2));
    case 2:
        return k > 0 && k < steps && ! body(k, at);
    case 3:
        return body(k / 2, at);
    default:
        return body(k, at);
    }
}

// Knobs 5 and 6 (WOGGLE and RATE, with SHIFT SEED and CLOCK) are the same on every tab but BEAT, which has knobs of its
// own, and FEEL and JAM, where knob 6 is KIT STYLE and a kit with a style has MORPH in WOGGLE's place, with BEAT over
// it. CLOCK FREE puts FREE RATE on RATE's knob. A fixed rhythm has its own count and length: those columns are unbound,
// so a turn cannot change a value that is not heard.
constexpr StripSpec tabStrip(Tab tab, bool free, bool fixedRhythm, bool styled, int drum = -1)
{
    constexpr std::string_view titles[] = {"RHYTHM SHIFT", "MOTION SHIFT", "BEAT SHIFT",   "FEEL SHIFT",
                                           "KIT SHIFT",    "NOTES SHIFT",  "TRACKS SHIFT", "JAM SHIFT"};
    StripSpec s{
        kTabNames[tab],
        {"seq.gen.cell", "seq.gen.roll", "seq.gen.activity", "seq.gen.pocket", "seq.gen.woggle",
         free ? "seq.gen.freeRate" : "seq.gen.rate"},
        1u << 4,
        {"seq.gen.rotate", "seq.gen.maxCount", "seq.gen.response", "seq.gen.drift", "seq.gen.seed", "seq.gen.clock"},
        titles[tab]};
    if (tab == Rhythm)
    {
        s.columns[1] = fixedRhythm ? "" : "seq.gen.hits";
        s.columns[2] = fixedRhythm ? "" : "seq.gen.length";
        s.columns[3] = "seq.gen.rotate";
        s.shiftColumns[0] = "seq.gen.part";
        s.shiftColumns[1] = "seq.gen.roll";
        s.shiftColumns[2] = "seq.gen.activity";
        s.shiftColumns[3] = "seq.gen.route";
    }
    else if (tab == Motion)
    {
        s.columns[0] = "seq.gen.smooth";
        s.columns[1] = "seq.gen.disturb";
        s.columns[2] = "seq.gen.input";
        s.columns[3] = "seq.gen.drift";
        s.shiftColumns[0] = "seq.gen.hitDepth";
        s.shiftColumns[1] = "seq.gen.turnDepth";
        s.shiftColumns[2] = "seq.gen.velDepth";
        s.shiftColumns[3] = "seq.gen.roll";
    }
    else if (tab == Kit)
    {
        s.columns[0] = drum >= 0 ? kDrumNoteKeys[drum] : "seq.gen.kit"; // DRUM MACHINE: the selected drum's note
        s.shiftColumns[0] = "seq.gen.cell";
    }
    else if (tab == Beat)
    {
        s.columns = {"seq.gen.style", "seq.gen.beat",   "seq.gen.nextBeat",
                     "seq.gen.morph", "seq.gen.travel", "seq.gen.mine"};
        s.groupMask = 1u << 1 | 1u << 5;
        s.shiftColumns = {"seq.gen.feel",     "seq.gen.roll",   "seq.gen.maxCount",
                          "seq.gen.activity", "seq.gen.pocket", "seq.gen.seed"};
    }
    else if (tab == Feel || tab == Jam)
    {
        s.columns[0] = "seq.gen.feel";
        s.columns[5] = "seq.gen.style";
        if (styled)
        {
            s.columns[4] = "seq.gen.morph";
            s.shiftColumns[4] = "seq.gen.beat";
            s.shiftColumns[5] = "seq.gen.seed";
        }
    }
    return s;
}

// NOTES has the part's own six. Before the track has a part there is only the kit's style: the tiles pick the part.
constexpr StripSpec notesStrip(bool part, bool chords, bool sampled)
{
    StripSpec s = tabStrip(Notes, false, false, false);
    s.groupMask = 1u << 5;
    s.columns = {"", "", "", "", "", "seq.gen.style"};
    s.shiftColumns = {};
    if (part)
    {
        s.columns = {"seq.gen.line",   "seq.gen.motion",                       "seq.gen.noteLength",
                     "seq.gen.octave", chords ? "seq.gen.tones" : "", "seq.gen.key"};
        s.shiftColumns = {kChordKeys[0], kChordKeys[1], kChordKeys[2],
                          kChordKeys[3], sampled ? "seq.gen.sampleKey" : "", "seq.gen.scale"};
    }
    return s;
}

// What can change the hits from pass to pass. PATCH must reach half a step before rounding can move a hit. A held bar
// and a frozen MIDI FX take repeat their take.
struct RhythmChange
{
    bool random = false, woggle = false, phrase = false, kit = false, chance = false, lfo = false;
    bool any() const noexcept { return random || woggle || phrase || kit || chance || lfo; }
};
RhythmChange rhythmChange(const GenerateView& v) noexcept
{
    if (v.frozen || v.performance == 3)
        return {};
    const int n = std::max(1, v.effectiveLength);
    const bool partial = v.hits > 0 && v.hits < n;
    RhythmChange c;
    c.random = ! v.fixed && v.cellName == "RANDOM" && partial;
    c.phrase = (v.phraseLive() && v.phrase != 0) || v.turns;
    c.woggle = ! v.groove &&
               ((! v.fixedRhythm() && v.toHits && (v.woggle * v.hitDepth + 50) / 100 * std::max(1, n / 4) >= 50) ||
                ((v.fixedRhythm() || partial) && v.toRotate &&
                 (v.woggle * v.turnDepth + 50) / 100 * std::max(1, n / 2) >= 50));
    c.kit = v.kitVaries;
    c.chance = v.variesByStep;
    c.lfo = v.preStepLfo;
    return c;
}

class GenerateBody final : public Widget, public StripOwner, public LeaveGuard, public HoldOwner
{
public:
    explicit GenerateBody(const BodyArgs& a) noexcept
        : host_(a.host),
          tab_(a.host != nullptr ? static_cast<Tab>(std::clamp(a.host->state().generateTab, 0, kTabCount - 1))
                                 : Rhythm),
          bank_(a.host != nullptr ? (a.host->state().selectedTrack - 1) / kBankRows : 0)
    {
    }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto v = currentView();
        const int track = host_ != nullptr ? host_->state().selectedTrack : 1;
        const std::uint32_t trackInk = host_ != nullptr ? padInk(*host_, track) : theme::trackColour(track);
        const std::uint32_t liveInk = v.enabled ? trackInk : theme::withOpacity(trackInk, 0.42f);

        buildTopBar(dl, ctx, v, trackInk);
        if (tab_ == Tracks)
            buildTracks(dl, ctx, v);
        else
        {
            buildWheel(dl, ctx, v, trackInk, liveInk);
            draw::plotPanel(dl, ctx.palette, kPage, tk::radiusM);
            switch (tab_)
            {
            case Motion:
                buildMotion(dl, ctx, v, trackInk, liveInk);
                break;
            case Beat:
                buildBeat(dl, ctx, v);
                break;
            case Feel:
                buildFeel(dl, ctx, v);
                break;
            case Kit:
                buildKit(dl, ctx, v);
                break;
            case Notes:
                buildNotes(dl, ctx, v, liveInk);
                break;
            case Jam:
                buildJam(dl, ctx, v);
                break;
            default:
                buildRhythm(dl, ctx, v, liveInk);
                break;
            }
            buildStepStrip(dl, ctx, v, liveInk);
        }
        buildFocus(dl, ctx.palette, v);
        drawnBar_ = shownBar();
        drawnPlaying_ = host_ != nullptr && host_->state().playing;
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        // A hardware BAR change can arrive without a touch. Draw once more on STOP to clear the playhead.
        return host_->state().playing || drawnPlaying_ || shownBar() != drawnBar_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (grab_ && ! grabbed(currentControls()))
            letGo(); // the track or the project changed under it
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const auto v = currentControls();
            if (grabbed(v))
                turnStop(v, focused(stops(v)), e.value);
            else if (! pushed_) // a push holds a JAM gesture
                moveFocus(stops(v), e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            pushStop();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Release)
        {
            if (pushed_ && ! latch_ && gesture_ != 0)
                stopGesture();
            pushed_ = false;
            pressed_ = PressNone;
            unhear();
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // --- Knob strip (StripOwner): tab tap jumps back to SEQUENCE. WRITE STEPS is the top bar's button, not a knob, so
    // a stray turn cannot rewrite the pattern.
    bool activateStripTab() override
    {
        if (host_ == nullptr)
            return false;
        host_->open("track.sequence");
        return true;
    }

    const StripSpec* contextualStrip() const override
    {
        // [tab][CLOCK FREE][a fixed rhythm][a kit with a style]
        static constexpr auto strips = []
        {
            std::array<std::array<StripSpec, 8>, static_cast<std::size_t>(kTabCount)> all{};
            for (int t = 0; t < kTabCount; ++t)
                for (unsigned i = 0; i < 8; ++i)
                    all[static_cast<std::size_t>(t)][i] =
                        tabStrip(static_cast<Tab>(t), (i & 1) != 0, (i & 2) != 0, (i & 4) != 0);
            return all;
        }();
        static constexpr auto drumStrips = []
        {
            std::array<std::array<StripSpec, 2>, static_cast<std::size_t>(kDrums)> all{};
            for (int d = 0; d < kDrums; ++d)
                for (unsigned free = 0; free < 2; ++free)
                    all[static_cast<std::size_t>(d)][free] = tabStrip(Kit, free != 0, false, false, d);
            return all;
        }();
        static constexpr auto noteStrips = []
        {
            std::array<StripSpec, 8> all{};
            for (unsigned i = 0; i < 8; ++i)
                all[i] = notesStrip((i & 1) != 0, (i & 2) != 0, (i & 4) != 0);
            return all;
        }();
        const auto v = currentControls();
        if (tab_ == Notes)
            return &noteStrips[(v.melodic() ? 1u : 0u) | (v.kit == GenerateControls::kChords ? 2u : 0u) |
                               (v.sampled ? 4u : 0u)];
        if (tab_ == Kit && v.drums)
            return &drumStrips[static_cast<std::size_t>(v.drum)][v.clock == 1 ? 1 : 0];
        return &strips[static_cast<std::size_t>(tab_)]
                      [(v.clock == 1 ? 1u : 0u) | (v.fixedRhythm() ? 2u : 0u) | (v.style != kOriginal ? 4u : 0u)];
    }

    void stripColumn(int column, ParamColumnModel& c) const override
    {
        // Asked for every column of every frame: work nothing out unless CELL or a drum's NOTE is there, always on the
        // first knob.
        if (host_ == nullptr || column != 0 || c.spec == nullptr)
            return;
        const int t = host_->state().selectedTrack;
        if (c.spec == host_->values().spec("seq.gen.cell"))
        {
            if (! trackFlag(*host_, "seq.gen.kitCell", t) &&
                (trackFlag(*host_, "seq.gen.kit", t) ||
                 (trackFlag(*host_, "seq.gen.drums", t) && currentControls().drums)))
                c.valueText = "ROLE BEAT";
        }
        else if (tab_ == Kit && drumNoteOf(c.spec) >= 0 && c.value >= c.spec->maxValue) // what AUTO has found
            if (const auto v = currentControls(); v.drums)
                c.subReadout = v.drumNote >= 0 ? PianoRoll::noteName(v.drumNote) : std::string_view{"NO NOTE"};
    }

    bool stripTurn(int, const ColumnSpec& spec, int detents, bool fine) override
    {
        const auto v = currentControls();
        if (v.performance == 3) // a held bar replays its take
            return true;
        if (v.travel != 0 && &spec == host_->values().spec("seq.gen.morph"))
        {
            // On from where AUTO MORPH has taken the kit.
            setParam("seq.gen.morph", spec.step(static_cast<float>(v.morphNow), detents, fine));
            return true;
        }
        if (v.drums && drumNoteOf(&spec) == v.drum)
        {
            turnNote(v, detents);
            return true;
        }
        for (const auto key : kChordKeys)
            if (&spec == host_->values().spec(key))
                showChord(key);
        if (&spec != host_->values().spec("seq.gen.cell"))
            return false;
        turnCell(v, detents);
        return true;
    }

    // A popup takes the release of a gesture held by hand.
    void releaseHold() override
    {
        drag_ = Drag::None;
        pressed_ = PressNone;
        grab_ = pushed_ = touched_ = false;
        unhear();
        if (! latch_)
            stopGesture();
    }

private:
    // A held bar keeps to the tabs that still act on it: TRACKS for its mutes, JAM where it was caught.
    bool openTab(Tab tab)
    {
        if (tab == tab_)
            return true;
        if (currentControls().performance == 3 && tab != Tracks && tab != Jam)
        {
            host_->showToast("Release the held bar first");
            return false;
        }
        cancelInlineEdit();
        regions_ = false;
        tab_ = tab;
        host_->state().generateTab = tab;
        if (tab == Tracks)
            bank_ = (host_->state().selectedTrack - 1) / kBankRows;
        return true;
    }

    // FEEL and JAM play the generator: their step taps pin its hits. The other tabs edit the pattern's own steps, and
    // so does every tab of a DRUM MACHINE, whose drums have no pins.
    bool pinsSteps(const GenerateControls& v) const noexcept { return (tab_ == Feel || tab_ == Jam) && ! v.drums; }

    // Which drum's NOTE a knob has, -1 = none.
    int drumNoteOf(const ColumnSpec* spec) const
    {
        for (int d = 0; d < kDrums; ++d)
            if (spec == host_->values().spec(kDrumNoteKeys[d]))
                return d;
        return -1;
    }
    bool autoNote(const GenerateControls& v) const
    {
        const auto* spec = params::find(kDrumNoteKeys[v.drum]);
        return spec != nullptr &&
               trackParam(*host_, kDrumNoteKeys[v.drum], host_->state().selectedTrack,
                          static_cast<float>(spec->defaultValue)) >= static_cast<float>(spec->maxValue);
    }
    // From AUTO the note goes on from the one AUTO has found. Returns the note.
    int turnNote(const GenerateControls& v, int detents)
    {
        const auto* spec = params::find(kDrumNoteKeys[v.drum]);
        if (spec == nullptr)
            return -1;
        constexpr int kKick = 36; // General MIDI's
        const int from = v.drumNote >= 0 ? v.drumNote : kKick;
        const int next = std::clamp(from + detents, 0, static_cast<int>(spec->maxValue) - 1);
        setParam(kDrumNoteKeys[v.drum], static_cast<float>(next));
        return next;
    }
    void selectDrum(int drum) { host_->state().generateDrum = std::clamp(drum, 0, kDrums - 1); }

    // A tile or a note key sounds its drum under the finger while the pattern is stopped.
    void hear(int note)
    {
        const auto& s = host_->state();
        if (note >= 0 && ! s.playing && ! s.recArmed)
            hearing_ = host_->command({"note.audition", s.trackScope(), note, 100});
    }
    void unhear()
    {
        if (hearing_)
            host_->command({"note.audition"});
        hearing_ = false;
    }

    GenerateControls currentControls() const
    {
        if (host_ != nullptr)
            if (const auto* v = host_->viewAs<GenerateControls>("generate.controls"))
                return *v;
        return currentView(); // standalone hosts may only provide the full view
    }

    GenerateView currentView() const
    {
        if (host_ != nullptr)
            if (const auto* v = host_->viewAs<GenerateView>("generate"); v != nullptr)
                return *v;
        // Fallback from ParamSource so standalone GUI tests render cleanly without an engine.
        GenerateView v;
        if (host_ != nullptr)
        {
            const int t = host_->state().selectedTrack;
            v.enabled = std::lround(trackParam(*host_, "seq.gen.on", t, 0)) != 0;
            v.kit = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.kit", t, 0)));
            v.kitCell = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.kitCell", t, 0))) != 0;
            v.fixed = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.fixed", t, 0))) != 0;
            v.activity = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.activity", t, 50)));
            v.pocket = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.pocket", t, 0)));
            v.maxCount = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.maxCount", t, 4)));
            v.response = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.response", t, 100)));
            v.listen = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.listen", t, 0)));
            v.relation = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.relation", t, 0)));
            v.phrase = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.phrase", t, 0)));
            v.balance = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.balance", t, 50)));
            v.pins = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.pins", t, 0)));
            v.rests = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rests", t, 0)));
            v.hitDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.hitDepth", t, 100)));
            v.turnDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.turnDepth", t, 100)));
            v.velDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.velDepth", t, 100)));
            v.feel = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.feel", t, 0)));
            v.style =
                std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.style", t, 0))), 0, kStyles - 1);
            v.beat =
                std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.beat", t, 0))), 0, kBeatPicks - 1);
            v.nextBeat = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.nextBeat", t, 1))), 0,
                                    kBeatPicks - 1);
            v.morph = v.morphNow = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.morph", t, 0)));
            v.travel = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.travel", t, 0)));
            v.mine = std::lround(trackParam(*host_, "seq.gen.mine", t, 0)) != 0;
            v.phraseReact = std::lround(trackParam(*host_, "seq.gen.phraseReact", t, 0)) != 0;
            v.hits = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.hits", t, 4)));
            v.length = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.length", t, 16)));
            v.rotate = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rotate", t, 0)));
            v.part = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.part", t, 0))), 0, 3);
            v.woggle = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.woggle", t, 0)));
            v.rate = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rate", t, 3))), 0, 5);
            v.smooth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.smooth", t, 35)));
            v.disturb = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.disturb", t, 30)));
            v.burst = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.roll", t, 0)));
            if (v.burst == 0)
            {
                v.burst = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.burst", t, 0)));
                v.legacyBurst = v.burst > 0;
            }
            v.route = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.route", t, 0))), 0, 2);
            v.seed = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.seed", t, 0)));
            v.cell = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.cell", t, 0)));
            v.groove = std::lround(trackParam(*host_, "seq.gen.groove", t, 0)) != 0;
            v.toHits = std::lround(trackParam(*host_, "seq.gen.toHits", t, 1)) != 0;
            v.toRotate = std::lround(trackParam(*host_, "seq.gen.toRotate", t, 1)) != 0;
            v.toVel = std::lround(trackParam(*host_, "seq.gen.toVel", t, 1)) != 0;
            v.input = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.input", t, 0))), 0, 1);
            v.drift = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.drift", t, 0))), 0, 100);
            v.clock = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.clock", t, 0))), 0, 1);
            v.freeRate =
                std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.freeRate", t, 10))), 0, 23); // 1 Hz
            if (const auto* spec = params::find("seq.gen.cell");
                spec != nullptr && v.cell >= 0 && static_cast<std::size_t>(v.cell) < spec->enumLabels.size())
                v.cellName = spec->enumLabels[static_cast<std::size_t>(v.cell)];
        }
        v.effectiveLength = v.length == 0 ? 16 : std::clamp(v.length, 1, 32);
        v.wheelSteps = std::clamp(v.effectiveLength, 1, GenerateView::kMaxWheelSteps);
        v.liveHits = std::clamp(v.hits, 0, v.effectiveLength);
        v.liveRotate = v.rotate;
        for (int pt = 0; pt < 4; ++pt)
        {
            std::uint32_t m = 0;
            for (int i = 0; i < v.wheelSteps; ++i)
                if (fallbackEuclid(v.liveHits, v.effectiveLength, v.liveRotate, pt, i))
                    m |= std::uint32_t{1} << i;
            v.partMasks[static_cast<std::size_t>(pt)] = m;
        }
        v.basePartMask = v.partMasks[static_cast<std::size_t>(v.part)];
        v.wheelOut = v.basePartMask;
        for (int i = 0; i < v.wheelSteps; ++i)
            if (((v.wheelOut >> i) & 1u) != 0)
            {
                v.output.set(static_cast<std::size_t>(i));
                v.stepVel[static_cast<std::size_t>(i)] = 100;
                v.wheelVel[static_cast<std::size_t>(i)] = 100;
            }
        return v;
    }

    // The library opens on the chosen rhythm's region. Turning the page holds until another rhythm or track is chosen.
    int libraryPage(const GenerateControls& v) const noexcept
    {
        const int track = host_ != nullptr ? host_->state().selectedTrack : 1;
        return pageCell_ == v.cell && pageTrack_ == track ? page_ : params::genCellRegion(v.cell);
    }
    void showRegion(const GenerateControls& v, int region)
    {
        page_ = region;
        pageCell_ = v.cell;
        pageTrack_ = host_->state().selectedTrack;
        regions_ = false;
    }
    // The chosen rhythm replaces a role's beat in the same edit. The library follows it to its page.
    void chooseCell(const GenerateControls& v, int cell)
    {
        pageCell_ = -1;
        if (v.drums && v.drum != GenerateControls::kPerc) // the rhythm is PERC's: show it
        {
            selectDrum(GenerateControls::kPerc);
            host_->showToast("PERC plays the rhythm");
        }
        if (v.roled())
            editGen(host_->state().selectedTrack, 0, cell);
        else
            setParam("seq.gen.cell", static_cast<float>(cell));
    }

    int shownBar() const noexcept { return host_ != nullptr ? host_->state().bars.shown() : 0; }

    // Through the library in the order it is shown. From another region's page the turn starts on that page. With a KIT
    // role the first turn leaves the role's beat for the rhythm that was chosen before.
    void turnCell(const GenerateControls& v, int detents)
    {
        const int page = libraryPage(v);
        regions_ = false;
        if (page != params::genCellRegion(v.cell))
        {
            const auto cells = params::genRegionCells(page);
            chooseCell(v, detents < 0 ? cells.back() : cells.front());
        }
        else if (v.roled() && ! v.kitCell)
            chooseCell(v, v.cell);
        else if (const int cell = params::genCellTurn(v.cell, detents); cell != v.cell)
        {
            pageCell_ = -1;
            setParam("seq.gen.cell", static_cast<float>(cell));
        }
    }

    // --- the selector
    // ------------------------------------------------------------------------------------------------------
    Stops stops(const GenerateControls& v) const
    {
        using Act = Stop::Act;
        const bool held = v.performance == 3;
        Stops s;
        s.press(kActiveBtn, ! held);
        s.turn({kTabBar.x + kTabW * static_cast<float>(tab_), kTabBar.y, kTabW, kTabBar.h}, Act::Tabs);
        s.press(kWriteBtn, held || (v.enabled && ! performing(v)));
        s.press(kStepBtn);
        ++s.group;
        switch (tab_)
        {
        case Motion:
            motionStops(s, v);
            break;
        case Beat:
            beatStops(s, v);
            break;
        case Feel:
            feelStops(s, v);
            break;
        case Kit:
            kitStops(s, v);
            break;
        case Notes:
            noteStops(s, v);
            break;
        case Tracks:
            trackStops(s, held);
            return s;
        case Jam:
            jamStops(s, held);
            break;
        default:
            rhythmStops(s, v);
            break;
        }
        ++s.group;
        s.press(kBarTag, base::barCount(v.patternLength) > 1);
        for (int i = 0; i < base::kStepsPerBar; ++i)
            s.press(stepCellRect(i), ! held && v.editable(shownBar() * base::kStepsPerBar + i));
        ++s.group;
        if (tab_ != Rhythm) // it has ROTATE
        {
            constexpr float kOut = 81 * kPx;
            s.set({kWheelCx - kOut, kWheelCy - kOut, 2 * kOut, 2 * kOut}, kAdjustKeys[2], 1, ! held);
        }
        if (notHeard(v))
            s.press(kRouteSeg, ! held);
        else
            s.set(kRouteSeg, "seq.gen.route", 1, ! held);
        return s;
    }
    static void rhythmStops(Stops& s, const GenerateControls& v)
    {
        s.turn(around(rhythmTile(0), rhythmTile(15)), Stop::Act::Library);
        s.turn(kLibraryPage, Stop::Act::Region);
        s.set(around(partRowRect(0), partRowRect(3)), "seq.gen.part");
        for (int i = 0; i < 3; ++i)
            s.set(stepperRect(i), kAdjustKeys[i], 1, i == 2 || ! v.fixedRhythm());
    }
    static void motionStops(Stops& s, const GenerateControls& v)
    {
        s.turn(kModeSeg, Stop::Act::Mode);
        s.press(kClearMotion, v.hasWoggle());
        for (int i = 0; i < kJacks; ++i)
        {
            const auto r = jackRect(i);
            const bool answers = ! (i == 0 && v.fixedRhythm());
            s.press({r.x, r.y, kJackW, r.h}, answers && ! v.groove);
            s.set({r.x + kJackW, r.y, r.w - kJackW, r.h}, kDepthKeys[i], 5, answers && (i == 2 || ! v.groove));
        }
        s.set(kWoggleBar, "seq.gen.woggle", 5);
        s.set(kDriftBar, "seq.gen.drift", 5);
        s.press(kInputKey);
        s.press(kClockKey);
        const auto seed = seedButton(0);
        s.set({seed.x, seed.y, seedButton(1).right() - seed.x, seed.h}, "seq.gen.seed");
    }
    void beatStops(Stops& s, const GenerateControls& v) const
    {
        const bool styled = v.style != kOriginal;
        s.set(around(kStyleSegs[0], kStyleSegs[1]), "seq.gen.style");
        s.set(around(beatTile(0), beatTile(kBeats - 1)), deckKey(), 1, styled);
        s.press(kSeedKey, styled);
        s.set(kMorphBar, "seq.gen.morph", 5, styled);
        s.flip(kDeckSeg, deck_ == 1, styled);
        s.set(kTravelSeg, "seq.gen.travel", 1, styled);
        s.flip(kPartSeg, host_->state().generatePart);
        s.flip(kMineSeg, v.mine);
    }
    std::string_view deckKey() const noexcept { return deck_ == 0 ? "seq.gen.beat" : "seq.gen.nextBeat"; }
    int deckBeat(const GenerateControls& v) const noexcept { return deck_ == 0 ? v.beat : v.nextBeat; }
    static void feelStops(Stops& s, const GenerateControls& v)
    {
        s.set({kPad.x, kPad.y, 190, 23 * kPx}, "seq.gen.activity", 5);
        s.set({kPad.right() - 190, kPad.y, 190, 23 * kPx}, "seq.gen.pocket");
        s.set(kGrooveSeg, "seq.gen.feel", 25);
        s.set(kRollSeg, "seq.gen.roll", 25);
        s.set(kCountSeg, "seq.gen.maxCount");
        s.press(kClearPins, (v.pins | v.rests) != 0);
    }
    void kitStops(Stops& s, const GenerateControls& v) const
    {
        if (v.drums)
        {
            s.turn(around(drumTile(0), drumTile(kDrums - 1)), Stop::Act::Drum);
            s.press(kDrumOnKey, v.drumNote >= 0);
            s.turn(kDrumNote, Stop::Act::Note);
            s.press(kDrumAuto);
            s.flip(kPercSeg, v.kitCell);
            s.press(kDrumsKey);
            return;
        }
        s.set(around(roleTile(0), roleTile(2 * kRoleRow - 1)), "seq.gen.kit");
        s.flip(kBeatSeg, v.kitCell, v.kit != 0);
        s.press(linkKey(v));
        s.press(unlinkKey(v), v.linked != 0);
        if (v.drumsFit)
            s.press(kDrumsKey);
        if (v.melodic()) // it follows the whole kit
            return;
        s.turn(around(listenTile(0), listenTile(base::kTracks - 1)), Stop::Act::Lead);
        s.turn(kRelationSeg, Stop::Act::Relation, v.listen != 0 && ! trackFlag(*host_, "seq.gen.on", v.listen));
        s.set(kResponseBar, "seq.gen.response", 5);
    }
    static void noteStops(Stops& s, const GenerateControls& v)
    {
        if (! v.melodic())
        {
            for (int i = 0; i < kVoices; ++i)
                s.press(voiceTile(i));
            return;
        }
        s.turn(kVoiceSeg, Stop::Act::Voice);
        s.set(kKeyStep, "seq.gen.key");
        s.set(kScaleStep, "seq.gen.scale");
        for (int bar = 0; bar < kPhraseBars; ++bar)
            s.set(chordTile(bar), kChordKeys[bar]);
        const auto rows = noteRows(v);
        for (int i = 0; i < rows.count; ++i)
            s.set(rows.rect(i), rows.at(i).key, rows.at(i).drag ? 5 : 1, rows.at(i).live);
    }
    void trackStops(Stops& s, bool held) const
    {
        s.flip(kBankSeg, bank_ == 1);
        for (int row = 0; row < kBankRows; ++row, ++s.group)
        {
            const auto r = kitRow(row);
            s.press({r.x, r.y, 80, r.h});
            s.press({96, r.y, kTrackStepX - 96, r.h});
            s.set({kChanceX, r.y, kChanceW, r.h}, "seq.probability", 5, ! held, bank_ * kBankRows + row + 1);
        }
    }
    void jamStops(Stops& s, bool held) const
    {
        for (int bar = 0; bar < kPhraseBars; ++bar)
        {
            s.turn(around(shapeTile(bar, 0), shapeTile(bar, kPhraseBars - 1)), Stop::Act::Phrase, ! held, bar);
        }
        s.set(kBalanceBar, "seq.gen.balance", 5, ! held);
        s.press(kFillKey, ! held);
        s.press(kCatchKey);
        s.flip(kHoldSeg, latch_, ! held);
        for (int i = 0; i < static_cast<int>(std::size(kJamNames)); ++i)
            s.press(jamKey(i), ! held);
        s.turn(kRollStrip, Stop::Act::Roll, ! held);
    }

    void moveFocus(const Stops& s, int detents)
    {
        const int way = detents < 0 ? -1 : 1;
        const bool jump = host_->state().shift;
        for (int left = std::abs(detents); left > 0; --left)
        {
            const int from = s.at(focusIn(s)).group;
            int next = focusIn(s);
            for (int tries = 0; tries < s.count; ++tries)
            {
                next = (next + way + s.count) % s.count;
                if (s.at(next).live && (! jump || s.at(next).group != from))
                    break;
            }
            if (jump) // to the group's first control
                for (int i = next; i >= 0 && s.at(i).group == s.at(next).group; --i)
                    if (s.at(i).live)
                        next = i;
            focusOn(s, next);
        }
    }
    void focusOn(const Stops& s, int i)
    {
        focus_ = i;
        focusStop_ = s.at(i);
        showChord(focusStop_.key); // the row of degrees goes along
    }
    // Where the focused control is now. The page can change under it: another part, another track, more rows. One that
    // is gone leaves the focus to the first control of its tab.
    int focusIn(const Stops& s) const noexcept
    {
        if (focus_ < s.count && s.at(focus_).is(focusStop_))
            return focus_;
        for (int i = 0; i < s.count; ++i)
            if (s.at(i).is(focusStop_))
                return i;
        // Its place can do something else now: ROUTE, or the beats of the other deck. The rows of NOTES are of many
        // kinds.
        for (int i = 0; i < s.count; ++i)
            if (s.at(i).isAt(focusStop_) && (tab_ != Notes || s.at(i).group > 1))
                return i;
        for (int i = 0; i < s.count; ++i)
            if (s.at(i).group > 0 && s.at(i).live)
                return i;
        return kStopTabs;
    }
    const Stop& focused(const Stops& s) const noexcept { return s.at(focusIn(s)); }
    void showChord(std::string_view key)
    {
        if (const auto* bar = std::ranges::find(kChordKeys, key); bar != std::end(kChordKeys))
            chordBar_ = static_cast<int>(bar - std::begin(kChordKeys));
    }

    // A touched control takes the focus, so the selector goes on from there.
    void focusAt(float x, float y)
    {
        const auto s = stops(currentControls());
        if (contains(kTabBar, x, y))
            return focusOn(s, kStopTabs);
        for (int i = 0; i < s.count; ++i)
            if (s.at(i).live && contains(s.at(i).r, x, y))
                focusOn(s, i);
    }

    void pushStop()
    {
        const auto v = currentControls();
        if (grabbed(v))
            return letGo();
        const auto stop = focused(stops(v));
        if (! stop.live)
            return;
        if (stop.act != Stop::Act::Press)
        {
            grab_ = true;
            claimTarget(v);
            return;
        }
        pushed_ = true;
        press(stop.x, stop.y); // STEP leaves the screen: nothing may follow
    }

    // The value in hand belongs to one track of one project. Another one, or a popup, lets go of it. JAM's ROLL strip
    // plays the whole kit, so it stays in hand from track to track.
    bool grabbed(const GenerateControls& v) const
    {
        return grab_ && (sameTarget(v) || (tab_ == Jam && focused(stops(v)).act == Stop::Act::Roll));
    }
    void letGo()
    {
        grab_ = false;
        if (! latch_ && ribbon_ != 0)
            stopGesture();
    }

    void turnStop(const GenerateControls& v, const Stop& stop, int detents)
    {
        const int track = host_->state().selectedTrack;
        switch (stop.act)
        {
        case Stop::Act::Set:
            turnValue(v, stop, detents);
            break;
        case Stop::Act::Tabs:
            if (openTab(static_cast<Tab>(std::clamp(tab_ + detents, 0, kTabCount - 1))))
                grab_ = true; // opening a tab ends every other edit
            break;
        case Stop::Act::Library:
            turnCell(v, detents);
            break;
        case Stop::Act::Region:
            showRegion(v, std::clamp(libraryPage(v) + detents, 0, static_cast<int>(params::genRegions().size()) - 1));
            break;
        case Stop::Act::Mode:
        {
            const int mode = v.fixed ? 0 : v.groove ? 1 : 2;
            if (const int next = std::clamp(mode + detents, 0, 2); next != mode)
                editGen(track, 1, next);
            break;
        }
        case Stop::Act::Lead:
            turnLead(v, detents);
            break;
        case Stop::Act::Relation:
            if (const int next = std::clamp(v.relation + detents, 0, static_cast<int>(std::size(kRelations)) - 1);
                stop.live && next != v.relation)
                follow(v, v.listen, next);
            break;
        case Stop::Act::Phrase:
        {
            const int shift = 2 * stop.index, shape = v.phrase >> shift & 3;
            if (const int next = std::clamp(shape + detents, 0, 3); next != shape)
                editGen(track, 3, (v.phrase & ~(3 << shift)) | (next << shift));
            break;
        }
        case Stop::Act::Drum:
            selectDrum(v.drum + detents);
            break;
        case Stop::Act::Note:
            turnNote(v, detents);
            break;
        case Stop::Act::Voice:
            pickVoice(v, std::clamp(voiceOf(v) + detents, 1, kVoices)); // OFF, for the finger, takes this control away
            break;
        case Stop::Act::Roll:
            setRibbon(v, std::clamp(ribbon(v) + detents * (host_->state().shift ? 1 : 5), 0, 100));
            break;
        default:
            break;
        }
    }
    void turnValue(const GenerateControls& v, const Stop& stop, int detents)
    {
        const auto scope = stop.index != 0 ? host_->state().trackScope(stop.index) : host_->state().trackScope();
        const auto* spec = host_->values().spec(stop.key);
        if (spec == nullptr || ! stop.live)
            return;
        const bool journey = stop.key == "seq.gen.morph" && v.travel != 0; // on from where AUTO MORPH has taken the kit
        const float value = journey ? static_cast<float>(v.morphNow) : host_->values().get(stop.key, scope);
        float next = spec->step(value, detents, false);
        if (stop.by > 1 && ! host_->state().shift) // to the round values the control shows
        {
            const float by = static_cast<float>(stop.by), at = value / by;
            next = spec->clamp(((detents < 0 ? std::ceil(at) : std::floor(at)) + static_cast<float>(detents)) * by);
        }
        const ParamSource::ParamEdit edit{stop.key, next};
        if (next != value || journey)
            host_->values().setParams(scope, {&edit, 1}, dragGesture_);
    }
    // LISTEN TO: none, then every other track that plays its own steps.
    void turnLead(const GenerateControls& v, int detents)
    {
        const int way = detents < 0 ? -1 : 1;
        int lead = v.listen;
        for (int left = std::abs(detents), t = lead + way; left > 0 && t >= 0 && t <= base::kTracks; t += way)
            if (t == 0 || (t != host_->state().selectedTrack && ! trackFlag(*host_, "seq.gen.on", t)))
            {
                lead = t;
                --left;
            }
        if (lead != v.listen)
            follow(v, lead, lead == 0 ? 0 : v.relation != 0 ? v.relation : kAnswer);
    }

    void buildFocus(DrawList& dl, const tokens::Palette& p, const GenerateControls& v) const
    {
        if (host_ == nullptr)
            return;
        const auto r = focused(stops(v)).r;
        if (! grabbed(v))
            return draw::focusRing(dl, p, r, tk::radiusS);
        // In hand: a heavy frame, unlike the ring in weight as well as colour.
        dl.stroke({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, p.warn, 5, p.noir ? 0.0f : tk::radiusS);
    }

    void setParam(std::string_view key, float value)
    {
        if (host_ != nullptr)
            host_->values().set(key, host_->state().trackScope(), value);
    }

    void writeSteps(const GenerateControls& v)
    {
        if (v.enabled)
            host_->command({"seq.gen.print", host_->state().selectedTrack - 1, 0, 0});
    }

    static bool notHeard(const GenerateControls& v) noexcept { return v.enabled && ! v.ownPattern.empty(); }

    bool performing(const GenerateControls& v) const noexcept
    {
        return v.performance != 0 || gesture(v) != 0 || ribbon(v) != 0;
    }

    // WRITE STEPS' key: RELEASE while a bar is held, unavailable during a temporary gesture.
    void pressWrite(const GenerateControls& v)
    {
        if (v.performance == 3)
            sendLive(3, 0);
        else if (v.enabled && ! performing(v))
        {
            pressed_ = PressWrite;
            writeSteps(v);
        }
    }

    // A tap on the loop or the die names what can change the hits.
    void explainRhythm()
    {
        const auto v = currentView();
        const auto c = rhythmChange(v);
        if (! c.any())
        {
            host_->showToast(v.performance == 3 ? "The held bar repeats"
                             : v.frozen         ? "The frozen take repeats"
                                                : "The same hits play every pass");
            return;
        }
        char text[96];
        int length = std::snprintf(text, sizeof text, "Hits can change");
        const char* gap = ": ";
        const auto add = [&](bool on, const char* name)
        {
            if (! on)
                return;
            length += std::snprintf(text + length, sizeof text - static_cast<std::size_t>(length), "%s%s", gap, name);
            gap = ", ";
        };
        add(c.random, "RANDOM");
        add(c.woggle, "WOGGLE");
        add(c.phrase, "PHRASE");
        add(c.kit, "KIT");
        add(c.chance, "CHANCE");
        add(c.lfo, "LFO");
        host_->showToast(text);
    }

    // The rhythm indicator. It wears the top bar's key face: the loop is the green play token while the hits repeat,
    // the die steps through the theme's signal colours while they can change. It holds one shade while stopped, with
    // GENERATE off and under Reduce Motion. While GENERATE is off both dim.
    void buildRhythmBadge(DrawList& dl, const UiContext& ctx, const GenerateView& v, bool changing) const
    {
        const auto& p = ctx.palette;
        const bool shifts = v.enabled && host_ != nullptr && host_->state().playing && ! host_->state().reduceMotion;
        const std::uint32_t ink = ! changing ? p.play : shifts ? rhythmDiceInk(p, rhythmShiftTick(ctx.nowMs)) : p.mod;
        const float opacity = v.enabled ? 1.0f : 0.42f;
        const float cx = kRhythmBadge.x + kRhythmBadge.w * 0.5f;
        const float cy = kRhythmBadge.y + kRhythmBadge.h * 0.5f;
        draw::controlFace(dl, p, kRhythmBadge, v.enabled ? theme::mix(p.surface1, ink, 0.12f) : p.surface1, tk::radiusS,
                          false);
        constexpr float kIcon = 32.0f;
        glyph::draw(dl, changing ? glyph::Kind::Dice : glyph::Kind::Sync, cx - kIcon * 0.5f, cy - kIcon * 0.5f, kIcon,
                    theme::withOpacity(ink, opacity));
    }

    // A dot marks a tab that shapes this track's rhythm.
    static bool tabInUse(Tab tab, const GenerateControls& v) noexcept
    {
        switch (tab)
        {
        case Rhythm:
            return v.cell != 0 || v.part != 0;
        case Motion:
            return v.woggle != 0 || v.drift != 0;
        case Feel:
            return v.feel != 0 || v.burst != 0 || v.activity != 50 || v.pocket != 0 || (v.pins | v.rests) != 0;
        case Kit:
            return ! v.melodic() && (v.kit != 0 || v.listen != 0 || v.drums);
        case Notes:
            return v.melodic();
        case Jam:
            return v.phrase != 0;
        default:
            return false;
        }
    }

    void buildTopBar(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk) const
    {
        const auto& p = ctx.palette;
        const bool on = v.enabled;
        const bool held = v.performance == 3;
        draw::controlFace(dl, p, kActiveBtn, pressed_ == PressActive ? p.surface3 : (on ? p.accentWeak : p.surface2),
                          tk::radiusS, on);
        if (on)
            dl.stroke({kActiveBtn.x + 1, kActiveBtn.y + 1, kActiveBtn.w - 2, kActiveBtn.h - 2}, trackInk, 2,
                      tk::radiusS);
        // The lamp and the name are centred together.
        constexpr float kLamp = 22, kToName = 10;
        const std::string_view name = on ? "GEN ON" : "GEN OFF";
        const float width = kLamp + kToName + (ctx.measure ? ctx.measure(TextStyleId::Label, name) : 0.0f);
        const float left = kActiveBtn.x + (kActiveBtn.w - width) * 0.5f;
        draw::toggleLamp(dl, p, {left, kTopMid - 6, kLamp, 12}, on, trackInk);
        dl.text(left + kLamp + kToName, CapMid{kTopMid}, Align::Left, TextStyleId::Label, on ? p.text1 : p.text3, name);

        buildRhythmBadge(dl, ctx, v, rhythmChange(v).any());

        draw::controlFace(dl, p, kTabBar, p.surface2, tk::radiusS, false);
        for (int i = 0; i < kTabCount; ++i)
        {
            const RectF cell{kTabBar.x + kTabW * static_cast<float>(i), kTabBar.y, kTabW, kTabBar.h};
            // A tab's first pixel is the line before it, so its middle lies half a pixel further right.
            const float mid = cell.x + (cell.w + kPx) * 0.5f;
            const bool chosen = i == tab_;
            if (chosen)
                dl.fill({cell.x + 2 * kPx, cell.y + 2 * kPx, cell.w - 3 * kPx, cell.h - 4 * kPx}, p.accent,
                        tk::radiusXs);
            else if (i > 0 && i - 1 != tab_)
                dl.fill({cell.x, cell.y + 5 * kPx, kPx, cell.h - 10 * kPx}, p.border);
            const bool shut = held && i != Tracks && i != Jam;
            dl.text(mid, CapMid{kTopMid}, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, kTabNames[i], cell.w - 14),
                    chosen ? p.onAccent
                    : shut ? p.text3
                           : p.text1,
                    kTabNames[i]);
            if (tabInUse(static_cast<Tab>(i), v))
                dl.fill({mid - 6 * kPx, cell.bottom() - 8 * kPx, 12 * kPx, 3 * kPx}, chosen ? p.onAccent : trackInk, 2);
        }

        // Keep the edit range and the number of changed triggers visible before the tap.
        if (held)
            Button::draw(dl, ctx, kWriteBtn, {"RELEASE BAR", ButtonStyle::Primary});
        else if (performing(v))
            Button::draw(dl, ctx, kWriteBtn, {"LIVE ONLY", ButtonStyle::Plain, true});
        else if (! on)
            Button::draw(dl, ctx, kWriteBtn, {"WRITE STEPS", ButtonStyle::Plain, true});
        else
        {
            draw::controlFace(dl, p, kWriteBtn, pressed_ == PressWrite ? p.surface3 : p.surface2, tk::radiusS);
            const float mid = kWriteBtn.x + kWriteBtn.w * 0.5f;
            dl.text(mid, CapMid{kTopMid - 10}, Align::Centre, TextStyleId::Label, p.text1, "WRITE STEPS");
            char range[48];
            if (v.drums) // the strip shows one of the eight it writes
                std::snprintf(range, sizeof range, "%d-%d  ALL DRUMS", v.loopStart + 1, v.loopStart + v.loopLength);
            else
                std::snprintf(range, sizeof range, "%d-%d  +%d  -%d", v.loopStart + 1, v.loopStart + v.loopLength,
                              static_cast<int>(v.added.count()), static_cast<int>(v.gated.count()));
            dl.text(mid, CapMid{kTopMid + 10}, Align::Centre, TextStyleId::Caption,
                    v.gated.any() && ! v.drums ? p.warn : p.text2, range);
        }
        Button::draw(dl, ctx, kStepBtn, {"STEP", ButtonStyle::Plain});
    }

    static void caption(DrawList& dl, const UiContext& ctx, float x, float y, std::string_view text)
    {
        dl.text(x, CapMid{y}, Align::Left, TextStyleId::Label, ctx.palette.text2, text);
    }

    // A value the finger drags along its track. The strip's knob turns the same parameter.
    static void touchBar(DrawList& dl, const UiContext& ctx, RectF r, BarSpan span, std::string_view label,
                         std::string_view readout, int percent, bool active = true)
    {
        const auto& p = ctx.palette;
        draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
        const RectF track{span.x0, r.y + 6, span.x1 - span.x0, r.h - 12};
        dl.fill(track, p.bg, 3);
        const float level = track.w * static_cast<float>(std::clamp(percent, 0, 100)) / 100.0f;
        if (level > 0)
        {
            dl.fill({track.x, track.y, level, track.h}, active ? p.accentWeak : p.surface3, 3);
            dl.fill({std::max(track.x, track.x + level - 4), track.y, 4, track.h}, active ? p.accent : p.borderStrong,
                    1);
        }
        const CapMid mid{r.y + r.h * 0.5f};
        const auto ink = active ? p.text1 : p.text3;
        dl.text(r.x + 12, mid, Align::Left, TextStyleId::Label, ink, label);
        dl.text(r.right() - 12, mid, Align::Right, TextStyleId::Label, ink, readout);
    }

    static void percentBar(DrawList& dl, const UiContext& ctx, RectF r, BarSpan span, std::string_view label, int value,
                           bool live = true)
    {
        char text[20];
        std::snprintf(text, sizeof text, "%d%%", value);
        touchBar(dl, ctx, r, span, label, text, value, live && value > 0);
    }

    // --- RHYTHM
    // -------------------------------------------------------------------------------------------------------
    void buildRhythm(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        const bool roleBeat = v.roled() && (v.drums || ! v.kitCell) && ! v.roleName.empty();
        const auto regions = params::genRegions();
        const int page = libraryPage(v);
        const auto cells = params::genRegionCells(page);
        draw::controlFace(dl, p, kLibraryPage, regions_ ? p.accentWeak : p.surface2, tk::radiusS, regions_);
        dl.text(kLibraryPage.x + 10, CapMid{kLibraryPage.y + 14}, Align::Left, TextStyleId::Caption, p.text2,
                "LIBRARY");
        if (! regions_)
            glyph::draw(dl, glyph::Kind::ChevronDown, kLibraryPage.right() - 24, kLibraryPage.y + 6, tk::sizeIconS,
                        p.text2);
        dl.text(kLibraryPage.x + 10, CapMid{kLibraryPage.y + 35}, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption},
                         regions[static_cast<std::size_t>(page)], kLibraryPage.w - 20),
                p.text1, regions[static_cast<std::size_t>(page)]);
        if (regions_)
            for (int i = 0; i < static_cast<int>(regions.size()); ++i)
            {
                const auto tile = regionTile(i);
                const bool selected = i == page;
                draw::controlFace(dl, p, tile, selected ? p.accent : p.surface2, tk::radiusS);
                const auto ink = selected ? p.onAccent : p.text1;
                const auto name = regions[static_cast<std::size_t>(i)];
                dl.text(tile.x + tile.w * 0.5f, CapMid{tile.y + 50}, Align::Centre,
                        fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, name, tile.w - 16), ink,
                        name);
                char text[24];
                std::snprintf(text, sizeof text, "%d RHYTHMS", static_cast<int>(params::genRegionCells(i).size()));
                dl.text(tile.x + tile.w * 0.5f, CapMid{tile.y + 76}, Align::Centre, TextStyleId::Caption,
                        theme::withOpacity(ink, selected ? 0.85f : 0.65f), text);
            }
        else if (const auto* spec = params::find("seq.gen.cell"))
            for (int place = 0; place < static_cast<int>(cells.size()); ++place)
            {
                const int i = cells[static_cast<std::size_t>(place)];
                const auto tile = rhythmTile(place);
                const bool selected = i == v.cell && ! roleBeat;
                draw::controlFace(dl, p, tile, selected ? p.accent : p.surface2, tk::radiusS);
                const auto ink = selected ? p.onAccent : p.text1;
                const auto name = spec->enumLabels[static_cast<std::size_t>(i)];
                dl.text(tile.x + tile.w * 0.5f, CapMid{tile.y + 21}, Align::Centre,
                        fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, name, tile.w - 16), ink,
                        name);

                const auto rhythm = params::genCellPreview(i);
                if (! rhythm.steps)
                {
                    // EUCLID and RANDOM have no fixed pulses: they read HITS and LENGTH.
                    char text[32];
                    const int n = std::max(1, v.effectiveLength), hits = std::clamp(v.hits, 0, n);
                    if (v.fixedRhythm())
                        std::snprintf(text, sizeof text, "%s", i == 0 ? "HITS IN LENGTH" : "CHANCE");
                    else if (i == 0)
                        std::snprintf(text, sizeof text, "%d IN %d", hits, n);
                    else
                        std::snprintf(text, sizeof text, "%d%% CHANCE", 100 * hits / n);
                    dl.text(tile.x + tile.w * 0.5f, CapMid{tile.bottom() - 14}, Align::Centre, TextStyleId::Caption,
                            theme::withOpacity(ink, selected ? 0.85f : 0.65f), text);
                    continue;
                }
                // Keep the original BODY rhythm visible below the label, independent of the live part and patch.
                const auto hitInk = theme::withOpacity(ink, selected ? 0.85f : 0.60f),
                           restInk = theme::withOpacity(ink, selected ? 0.35f : 0.20f);
                const float pitch = (tile.w - 20.0f) / static_cast<float>(rhythm.steps);
                const float top = tile.bottom() - 18.0f;
                for (int step = 0; step < rhythm.steps; ++step)
                {
                    const bool hit = (rhythm.hits & (1u << step)) != 0;
                    const float x = tile.x + 10.0f + pitch * static_cast<float>(step);
                    dl.fill({x, top + (hit ? 0.0f : 3.5f), pitch - 2.0f, hit ? 9.0f : 2.0f}, hit ? hitInk : restInk,
                            1.0f);
                }
            }

        const int n = std::clamp(v.wheelSteps, 1, GenerateView::kMaxWheelSteps);
        for (int pt = 0; pt < 4; ++pt)
        {
            const RectF r = partRowRect(pt);
            const bool sel = pt == (v.part & 3);
            draw::controlFace(dl, p, r, sel ? p.accentWeak : p.surface2, tk::radiusS, sel);
            if (sel)
                dl.fill({r.x, r.y + 4, 4, r.h - 8}, liveInk, 1);
            const std::uint32_t mask = v.partMasks[static_cast<std::size_t>(pt)];
            const int count = std::popcount(mask);
            dl.text(r.x + 14, CapMid{r.y + 17}, Align::Left, TextStyleId::Label, sel ? p.text1 : p.text2,
                    kPartLabels[pt]);
            char cnt[24];
            std::snprintf(cnt, sizeof cnt, "%d HIT%s", count, count == 1 ? "" : "S");
            dl.text(r.right() - 10, CapMid{r.y + 17}, Align::Right, TextStyleId::Caption, sel ? liveInk : p.text3, cnt);

            // The part's pulses over the wheel's steps
            const float sx0 = r.x + 14, sw = r.w - 24, sy = r.y + 32, sh = 16;
            const float cellPitch = sw / static_cast<float>(n);
            const float cellW = std::max(2.0f, cellPitch - (n > 20 ? 1.5f : 2.5f));
            for (int i = 0; i < n; ++i)
            {
                const RectF c{sx0 + cellPitch * static_cast<float>(i), sy, cellW, sh};
                if (((mask >> i) & 1u) != 0)
                    dl.fill(c, sel ? liveInk : theme::withOpacity(p.text2, 0.70f), 1.5f);
                else
                    dl.fill({c.x, c.y + sh * 0.35f, c.w, sh * 0.3f}, i % 4 == 0 ? p.borderStrong : p.border, 1.0f);
                if (i == v.wheelPlayIndex)
                    dl.fill({c.x, c.y - 3, c.w, 2}, p.playhead);
            }
        }

        // A role's beat and a named rhythm bring their own count and length: the keys stay in place, without effect.
        const bool fixedRhythm = v.fixedRhythm();
        const int values[] = {fixedRhythm ? v.liveHits : v.hits, fixedRhythm ? v.effectiveLength : v.length, v.rotate};
        if (roleBeat)
        {
            char text[72];
            std::snprintf(text, sizeof text, "%.*s beat from KIT. %s", static_cast<int>(v.roleName.size()),
                          v.roleName.data(),
                          v.drums && v.drum != GenerateControls::kPerc ? "Tap a rhythm for PERC."
                                                                       : "Tap a rhythm to replace it.");
            const float left = stepperRect(0).x + 4;
            dl.text(
                left, CapMid{stepperRect(0).y + stepperRect(0).h * 0.5f}, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, text, stepperRect(1).right() - left),
                p.text2, text);
        }
        for (int i = roleBeat ? 2 : 0; i < 3; ++i)
        {
            const bool idle = fixedRhythm && i < 2;
            const auto r = stepperRect(i);
            const float mid = r.x + r.w * 0.5f;
            char text[12];
            std::snprintf(text, sizeof text, "%d", values[i]);
            dl.text(mid, CapMid{r.y + 13}, Align::Centre, TextStyleId::Caption, idle ? p.text3 : p.text2,
                    kAdjustNames[i]);
            dl.text(mid, CapMid{r.y + 35}, Align::Centre, TextStyleId::ValueS, idle ? p.text3 : p.text1,
                    ! idle && i == 1 && v.length == 0 ? "LOOP" : text);
            for (int side = 0; side < 2; ++side)
                plusMinus(dl, p, adjustButton(i, side), side == 1,
                          idle || (side == 0 ? values[i] <= 0 : values[i] >= (i == 2 ? 31 : 32)));
        }
    }

    static void plusMinus(DrawList& dl, const tokens::Palette& p, RectF r, bool plus, bool off)
    {
        const auto idle = p.cloudPop ? theme::withOpacity(p.surface1, 0.22f) : p.surface1;
        draw::controlFace(dl, p, r, off ? idle : p.surface2, tk::radiusS);
        const auto ink = off ? p.text3 : p.text1;
        const float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
        dl.fill({x - 11, y - 1.5f, 22, 3}, ink);
        if (plus)
            dl.fill({x - 1.5f, y - 11, 3, 22}, ink);
    }

    // The constant left panel: ROUTE, the wheel of what plays now, the rhythm's name and part.
    void buildWheel(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                    std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWheelPanel, tk::radiusM);
        if (notHeard(v))
        {
            // The plug-in's own sequencer covers every note: ROUTE has nothing to route until it takes them.
            constexpr std::size_t kLongest = 32;
            const auto plugin = v.ownPattern.substr(0, kLongest);
            char text[48];
            std::snprintf(text, sizeof text, "PLAY %.*s BY NOTES", static_cast<int>(plugin.size()), plugin.data());
            Button::draw(dl, ctx, kRouteSeg, {text, ButtonStyle::Primary});
        }
        else
            drawPillBar(dl, ctx, kRouteSeg, kRouteLabels, v.route, v.enabled ? trackInk : p.surface3, v.enabled,
                        v.performance == 3); // a held bar has its route already
        const auto name = v.roleName.empty() ? v.cellName : v.roleName;
        char drumRhythm[48];
        if (v.drums && v.roleName.empty()) // whose rhythm it is
            std::snprintf(drumRhythm, sizeof drumRhythm, "%.*s  %.*s", static_cast<int>(v.drumName.size()),
                          v.drumName.data(), static_cast<int>(name.size()), name.data());
        dl.text(kWheelPanel.x + 14, CapMid{kWheelNames}, Align::Left, TextStyleId::Label, p.text2,
                v.drums && v.roleName.empty() ? std::string_view{drumRhythm} : name);
        dl.text(kWheelPanel.right() - 14, CapMid{kWheelNames}, Align::Right, TextStyleId::Label, p.text2,
                kPartLabels[v.part & 3]);

        // Subtle crosshairs & concentric orbits
        const auto hair = theme::withOpacity(p.border, 0.55f);
        draw::hline(dl, kWheelCx - kWheelOuterR - 6, kWheelCx + kWheelOuterR + 6, kWheelCy, hair);
        draw::vline(dl, kWheelCx, kWheelCy - kWheelOuterR - 6, kWheelCy + kWheelOuterR + 6, hair);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelOuterR, 1.5f, p.borderStrong);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelInnerR, 1.0f, p.border);
        // 12 o'clock step-1 downbeat tick
        dl.fill({kWheelCx - 2, kWheelCy - kWheelOuterR - 14, 4, 8}, p.accent, 1);

        const int n = std::clamp(v.wheelSteps, 1, GenerateView::kMaxWheelSteps);
        // The polygon, playhead and both rings use the same directions until the wheel size changes.
        if (wheelSize_ != n)
        {
            wheelSize_ = n;
            for (int i = 0; i < n; ++i)
            {
                const float a = -kHalfPi + kTwoPi * static_cast<float>(i) / static_cast<float>(n);
                directions_[static_cast<std::size_t>(i)] = {std::cos(a), std::sin(a)};
            }
        }
        const auto posOf = [this](int idx, float radius, float& outX, float& outY) noexcept
        {
            const auto& dir = directions_[static_cast<std::size_t>(idx)];
            outX = kWheelCx + dir.x * radius;
            outY = kWheelCy + dir.y * radius;
        };

        // Euclidean polygon connecting active hits of the current part (or routed output in GATE)
        const std::uint32_t polyMask = v.route == 1 ? v.wheelOut : v.partMasks[static_cast<std::size_t>(v.part & 3)];
        std::array<float, GenerateView::kMaxWheelSteps> px{}, py{};
        int pCount = 0;
        for (int i = 0; i < n; ++i)
            if (((polyMask >> i) & 1u) != 0)
            {
                posOf(i, kWheelOuterR, px[static_cast<std::size_t>(pCount)], py[static_cast<std::size_t>(pCount)]);
                ++pCount;
            }
        const std::uint32_t polyInk = theme::withOpacity(liveInk, v.enabled ? 0.72f : 0.32f);
        if (pCount >= 2)
        {
            for (int k = 0; k < pCount; ++k)
            {
                const int next = (k + 1) % pCount;
                drawLine(dl, px[static_cast<std::size_t>(k)], py[static_cast<std::size_t>(k)],
                         px[static_cast<std::size_t>(next)], py[static_cast<std::size_t>(next)], 2.2f, polyInk);
            }
        }
        else if (pCount == 1)
            drawLine(dl, kWheelCx, kWheelCy, px[0], py[0], 2.0f, polyInk);

        // Live playhead spoke from center hub to active node
        if (v.wheelPlayIndex >= 0 && v.wheelPlayIndex < n)
        {
            float sx = 0, sy = 0, ex = 0, ey = 0;
            posOf(v.wheelPlayIndex, kWheelHubR + 2, sx, sy);
            posOf(v.wheelPlayIndex, kWheelOuterR, ex, ey);
            drawLine(dl, sx, sy, ex, ey, 2.0f, theme::withOpacity(p.playhead, 0.75f));
        }

        // Inner orbit: stored step-sequencer triggers
        for (int i = 0; i < n; ++i)
        {
            const bool st = ((v.wheelStored >> i) & 1u) != 0;
            if (! st)
                continue;
            float ix = 0, iy = 0;
            posOf(i, kWheelInnerR, ix, iy);
            const bool gated = ((v.wheelGated >> i) & 1u) != 0;
            if (gated)
                drawCircleStroke(dl, ix, iy, 4.0f, 1.5f, p.warn);
            else
                drawCircleFill(dl, ix, iy, 4.0f, p.text2);
        }

        // Outer orbit: Euclidean / output step nodes
        for (int i = 0; i < n; ++i)
        {
            float nx = 0, ny = 0;
            posOf(i, kWheelOuterR, nx, ny);
            const bool hit = ((v.wheelOut >> i) & 1u) != 0;
            const bool baseHit = ((v.basePartMask >> i) & 1u) != 0;
            const bool gated = ((v.wheelGated >> i) & 1u) != 0;
            const bool burst = v.wheelBurst[static_cast<std::size_t>(i)] >= 2;
            const bool play = i == v.wheelPlayIndex;

            if (baseHit && ! hit)
                drawCircleStroke(dl, nx, ny, 6.0f, 1.0f, theme::withOpacity(p.text3, 0.65f));
            if (hit)
            {
                const int vel = v.wheelVel[static_cast<std::size_t>(i)];
                const float nr = 6.5f + 3.5f * (static_cast<float>(std::clamp(vel, 40, 127) - 40) / 87.0f);
                drawCircleFill(dl, nx, ny, nr, liveInk);
                if (burst)
                {
                    drawCircleStroke(dl, nx, ny, nr + 3.0f, 1.5f, p.mod);
                    drawCircleFill(dl, nx, ny, 2.5f, p.onAccent);
                }
            }
            else if (gated)
            {
                drawCircleFill(dl, nx, ny, 5.0f, p.bg);
                drawCircleStroke(dl, nx, ny, 5.0f, 1.5f, p.warn);
            }
            else
            {
                drawCircleFill(dl, nx, ny, 3.8f, p.surface2);
                drawCircleStroke(dl, nx, ny, 3.8f, 1.0f, p.borderStrong);
            }
            if (play)
                drawCircleStroke(dl, nx, ny, 12.5f, 2.0f, p.playhead);
        }

        // Interactive Center Hub
        drawCircleFill(dl, kWheelCx, kWheelCy, kWheelHubR, p.surface2);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelHubR, v.enabled ? 2.0f : 1.5f,
                         v.enabled ? trackInk : p.borderStrong);
        char hub[24];
        if (v.cellName == "RANDOM")
            std::snprintf(hub, sizeof hub, "%d%%", 100 * v.liveHits / std::max(1, v.effectiveLength));
        else if (v.effectiveLength > n && v.part == 0)
            std::snprintf(hub, sizeof hub, "%d/%d", v.liveHits, v.effectiveLength);
        else
            std::snprintf(hub, sizeof hub, "%d/%d", std::popcount(v.partMasks[static_cast<std::size_t>(v.part & 3)]),
                          n);
        const auto hubStyle = fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label}, hub, 2 * kWheelHubR - 8);
        dl.text(kWheelCx, CapMid{kWheelCy - 7}, Align::Centre, hubStyle, v.enabled ? p.text1 : p.text3, hub);
        dl.text(kWheelCx, CapMid{kWheelCy + 14}, Align::Centre, TextStyleId::Caption, v.enabled ? trackInk : p.warn,
                ! v.enabled              ? "OFF"
                : v.drumRests()          ? "RESTS"
                : (v.part & 3) != 0      ? kPartLabels[v.part & 3]
                : v.cellName == "RANDOM" ? "ODDS"
                                         : "HITS");
    }

    // --- MOTION
    // -------------------------------------------------------------------------------------------------------
    void buildMotion(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                     std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        const int mode = v.fixed ? 0 : v.groove ? 1 : 2;
        drawPillBar(dl, ctx, kModeSeg, kModeNames, mode, p.accent);
        const auto hint = kModeHints[mode];
        const float room = kClearMotion.x - kModeSeg.right() - 24;
        dl.text(kModeSeg.right() + 12, CapMid{kModeSeg.y + kModeSeg.h * 0.5f}, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, hint, room), p.text2, hint);
        Button::draw(dl, ctx, kClearMotion, {"CLEAR", ButtonStyle::Plain, ! v.hasWoggle(), pressed_ == PressClear});

        buildScope(dl, ctx, v, liveInk);
        buildDestinations(dl, ctx, v, liveInk);

        percentBar(dl, ctx, kWoggleBar, barSpan(kWoggleBar), "WOGGLE", v.woggle);
        percentBar(dl, ctx, kDriftBar, barSpan(kDriftBar), "DRIFT", v.drift);

        // INPUT feeds the destinations the woggled or the stepped trace, in that trace's colour.
        const bool stepped = v.input == 1;
        draw::controlFace(dl, p, kInputKey, pressed_ == PressInput ? p.surface3 : p.surface2, tk::radiusS);
        const CapMid row{kInputKey.y + kInputKey.h * 0.5f};
        dl.text(kInputKey.x + 10, row, Align::Left, TextStyleId::Caption, p.text2, "INPUT");
        const auto name = kInputNames[stepped ? 1 : 0];
        dl.text(kInputKey.right() - 10, row, Align::Right,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, name, kInputKey.w - 74),
                stepped ? steppedInk(p, liveInk) : liveInk, name);
        char text[24];
        if (v.clock == 1)
            freeText(text, sizeof text, v.freeRate);
        else
            std::snprintf(text, sizeof text, "SYNC %s", kRateNames[std::clamp(v.rate, 0, 5)]);
        Button::draw(dl, ctx, kClockKey, {text, ButtonStyle::Plain, false, pressed_ == PressClock});

        for (int side = 0; side < 2; ++side)
            plusMinus(dl, p, seedButton(side), side == 1, false);
        const float left = seedButton(0).right(), right = seedButton(1).x;
        const CapMid mid{seedButton(0).y + seedButton(0).h * 0.5f};
        dl.text(left + 14, mid, Align::Left, TextStyleId::Label, p.text2, "SEED");
        if (v.seed == 0)
            std::snprintf(text, sizeof text, "LINK");
        else
            std::snprintf(text, sizeof text, "S%02d", v.seed);
        dl.text(right - 14, mid, Align::Right, TextStyleId::ValueS, v.seed == 0 ? trackInk : p.text1, text);
    }

    static std::uint32_t steppedInk(const tokens::Palette& p, std::uint32_t liveInk) noexcept
    {
        return liveInk == p.accent ? p.text2 : p.accent;
    }

    void buildScope(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        // Oscilloscope plot well
        dl.fill(kScope, p.bg, tk::radiusS);
        dl.stroke(kScope, p.border, 1, tk::radiusS);
        const float midY = kScope.y + kScope.h * 0.5f;
        const float ampY = (kScope.h - 64.0f) * 0.5f;
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY, p.borderStrong);
        const auto subGrid = theme::withOpacity(p.border, 0.45f);
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY - ampY * 0.5f, subGrid);
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY + ampY * 0.5f, subGrid);

        constexpr int N = GenerateView::kTraceSamples;
        const float dx = (kScope.w - 16.0f) / static_cast<float>(N - 1);
        const float x0 = kScope.x + 8.0f;
        const auto rawInk = steppedInk(p, liveInk);
        // The woggled trace at WOGGLE's depth; DRIFT's voltage gets its own trace, at DRIFT's.
        const float depthScale = std::clamp(static_cast<float>(v.woggle) / 100.0f, 0.0f, 1.0f);
        const auto yOf = [midY, ampY, depthScale](int val) noexcept
        {
            const float norm = std::clamp(static_cast<float>(val) / 1000.0f, -1.0f, 1.0f);
            return midY - norm * ampY * depthScale;
        };

        // Clock edge grid lines + top clock LEDs + burst ticks along bottom
        for (int i = 0; i < N; ++i)
        {
            const float x = x0 + dx * static_cast<float>(i);
            if (v.traceTick[static_cast<std::size_t>(i)] != 0)
            {
                draw::vline(dl, x, kScope.y + 12, kScope.bottom() - 14, subGrid);
                dl.fill({x - 2, kScope.y + 4, 4, 4}, theme::withOpacity(rawInk, 0.85f), 2);
            }
            if (v.traceBurst[static_cast<std::size_t>(i)] >= 2)
                dl.fill({x - 1.5f, kScope.bottom() - 12, 3, 9}, p.mod, 1);
        }

        // Rolls use the stepped source even at zero WOGGLE depth.
        const auto rawY = [midY, ampY](int val) { return midY - ampY * static_cast<float>(val) / 1000.0f; };
        const std::uint32_t stepInk = theme::withOpacity(rawInk, v.enabled ? 0.80f : 0.40f);
        for (int i = 0; i + 1 < N; ++i)
        {
            const float xa = x0 + dx * static_cast<float>(i);
            const float xb = x0 + dx * static_cast<float>(i + 1);
            const float ya = rawY(v.traceStepped[static_cast<std::size_t>(i)]);
            const float yb = rawY(v.traceStepped[static_cast<std::size_t>(i + 1)]);
            dl.fill({xa, ya - 0.75f, xb - xa + 1.0f, 1.5f}, stepInk);
            if (std::abs(yb - ya) > 0.5f)
                dl.fill({xb - 0.75f, std::min(ya, yb), 1.5f, std::abs(yb - ya)}, stepInk);
        }

        // Woggled / Slewed CV trace (track color + subtle wash)
        const std::uint32_t washInk = theme::withOpacity(liveInk, v.enabled ? 0.14f : 0.06f);
        for (int i = 0; i + 1 < N; ++i)
        {
            const float xa = x0 + dx * static_cast<float>(i);
            const float xb = x0 + dx * static_cast<float>(i + 1);
            const float ya = yOf(v.traceWoggled[static_cast<std::size_t>(i)]);
            const float yb = yOf(v.traceWoggled[static_cast<std::size_t>(i + 1)]);
            const float ym = (ya + yb) * 0.5f;
            dl.fill({xa, std::min(ym, midY), xb - xa, std::abs(midY - ym)}, washInk);
            drawLine(dl, xa, ya, xb, yb, 2.4f, liveInk);
        }

        // DRIFT's voltage, the one that times the steps (driftWave), at DRIFT's depth
        if (v.drift > 0)
        {
            const float driftScale = static_cast<float>(v.drift) / 100.0f;
            const std::uint32_t driftInk = theme::withOpacity(p.text1, v.enabled ? 0.85f : 0.40f);
            for (int i = 0; i + 1 < N; ++i)
            {
                const float xa = x0 + dx * static_cast<float>(i);
                const float xb = x0 + dx * static_cast<float>(i + 1);
                const auto yOfDrift = [&](int at)
                {
                    const auto val = static_cast<float>(v.traceDrift[static_cast<std::size_t>(at)]);
                    return midY - ampY * driftScale * val / 1000.0f;
                };
                const float ya = yOfDrift(i), yb = yOfDrift(i + 1);
                drawLine(dl, xa, ya, xb, yb, 1.6f, driftInk);
            }
        }

        // Live playhead cursor on scope
        if (v.tracePlayX >= 0.0f)
        {
            const float px = x0 + (kScope.w - 16.0f) * std::clamp(v.tracePlayX, 0.0f, 1.0f);
            const float py = v.input == 1 ? rawY(v.liveStepped) : yOf(v.liveWoggled);
            dl.fill({px - 0.5f, kScope.y + 4, 1.5f, kScope.h - 8}, theme::withOpacity(p.playhead, 0.65f));
            drawCircleFill(dl, px, py, 5.0f, p.playhead);
        }

        // Scope legend with color swatches. The trace patched as INPUT is underlined.
        const bool stepped = v.input == 1;
        dl.fill({kScope.x + 10, kScope.y + 18, 6, 6}, rawInk, 3);
        dl.text(kScope.x + 22, CapMid{kScope.y + 21}, Align::Left, TextStyleId::Caption, rawInk, "STEPPED");
        dl.fill({kScope.x + 102, kScope.y + 18, 6, 6}, liveInk, 3);
        dl.text(kScope.x + 114, CapMid{kScope.y + 21}, Align::Left, TextStyleId::Caption, liveInk, "WOGGLED");
        dl.fill({kScope.x + (stepped ? 10.0f : 102.0f), kScope.y + 30, 76, 2}, stepped ? rawInk : liveInk, 1);
        if (v.drift > 0)
        {
            dl.fill({kScope.x + 202, kScope.y + 18, 6, 6}, p.text1, 3);
            char text[24];
            std::snprintf(text, sizeof text, "DRIFT %+.2f",
                          static_cast<double>(v.liveDrift) / GenerateView::kDriftUnits);
            dl.text(kScope.x + 214, CapMid{kScope.y + 21}, Align::Left, TextStyleId::Caption, p.text1, text);
        }
        char winLbl[20];
        if (v.traceWindowSteps >= base::kStepsPerBar && v.traceWindowSteps % base::kStepsPerBar == 0)
            std::snprintf(winLbl, sizeof winLbl, "%d BAR%s", v.traceWindowSteps / base::kStepsPerBar,
                          v.traceWindowSteps == base::kStepsPerBar ? "" : "S");
        else
            std::snprintf(winLbl, sizeof winLbl, "%d STEPS", v.traceWindowSteps);
        dl.text(kScope.right() - 10, CapMid{kScope.bottom() - 14}, Align::Right, TextStyleId::Caption, p.text3, winLbl);
    }

    // WOGGLE's destinations. EVOLVE moves HITS and ROTATE; FIXED and REACT keep the hits, so those two rows show the
    // timing range instead and only VEL's depth stays live.
    void buildDestinations(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        int low = 127, high = 0, early = 0, late = 0;
        for (std::size_t i = 0; i < v.stepVel.size(); ++i)
            if (v.output[i])
            {
                low = std::min<int>(low, v.stepVel[i]);
                high = std::max<int>(high, v.stepVel[i]);
                early = std::max<int>(early, -v.stepTiming[i]);
                late = std::max<int>(late, v.stepTiming[i]);
            }
        const bool heard = v.output.any() && ! v.frozen;
        const bool patched[kJacks] = {v.toHits, v.toRotate, v.toVel};
        const int depths[kJacks] = {v.hitDepth, v.turnDepth, v.velDepth};
        char text[40];
        for (int i = 0; i < kJacks; ++i)
        {
            const RectF r = jackRect(i);
            const CapMid mid{r.y + r.h * 0.5f};
            if (i < 2 && (v.groove || (i == 0 && v.fixedRhythm())))
            {
                bool moved = false, named = false;
                if (! v.groove)
                    std::snprintf(text, sizeof text, "PRESET COUNT");
                else if (v.frozen)
                    std::snprintf(text, sizeof text, "%s", i == 0 ? "FROZEN TAKE" : "");
                else if (! v.hasWoggle())
                    std::snprintf(text, sizeof text, "%s", i == 0 ? "TURN WOGGLE UP" : "FOR ACCENTS AND TIMING");
                else if (! heard)
                    std::snprintf(text, sizeof text, "%s", i == 0 ? "NO HITS" : "");
                else
                {
                    const int amount = i == 0 ? early : late;
                    moved = amount != 0;
                    named = true;
                    std::snprintf(text, sizeof text, "%.1f%%", 100.0 * amount / GenerateView::kDriftUnits);
                }
                dl.stroke({r.x + 0.5f, r.y + 0.5f, r.w - 1, r.h - 1}, p.border, 1, tk::radiusS);
                if (named)
                {
                    dl.text(r.x + 14, mid, Align::Left, TextStyleId::Label, p.text2, i == 0 ? "EARLY" : "LATE");
                    dl.text(r.right() - 14, mid, Align::Right, TextStyleId::Label, moved ? p.mod : p.text3, text);
                }
                else
                    dl.text(r.x + 14, mid, Align::Left, TextStyleId::Label, p.text3, text);
                continue;
            }
            const bool on = patched[i] || v.groove; // a groove always accents
            const RectF jack{r.x, r.y, kJackW, r.h};
            draw::controlFace(dl, p, jack,
                              pressed_ == PressJack + i ? p.surface3
                              : on                      ? p.accentWeak
                                                        : p.surface2,
                              tk::radiusS, on);
            const float cy = r.y + r.h * 0.5f, jx = r.x + 18;
            if (on)
                drawCircleFill(dl, jx, cy, 6.0f, liveInk);
            drawCircleStroke(dl, jx, cy, 9.0f, 2.0f, on ? liveInk : p.borderStrong);
            dl.text(r.x + 36, mid, Align::Left,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, kJackNames[i], kJackW - 42),
                    on ? p.text1 : p.text3, kJackNames[i]);

            const auto span = jackSpan(i);
            const RectF track{span.x0, r.y + 5, span.x1 - span.x0, r.h - 10};
            dl.fill(track, p.bg, 3);
            const float level = track.w * static_cast<float>(std::clamp(depths[i], 0, 100)) / 100.0f;
            if (level > 0)
            {
                dl.fill({track.x, track.y, level, track.h}, on ? p.accentWeak : p.surface3, 3);
                dl.fill({std::max(track.x, track.x + level - 4), track.y, 4, track.h}, on ? p.accent : p.borderStrong,
                        1);
            }
            // What the destination carries now
            text[0] = 0;
            bool moved = false;
            if (on && i < 2)
            {
                const int move = i == 0 ? v.hitDelta : v.rotDelta;
                moved = move != 0;
                std::snprintf(text, sizeof text, "%+d", move);
            }
            else if (on && heard && v.woggle > 0)
            {
                moved = low != high;
                std::snprintf(text, sizeof text, low == high ? "%d" : "%d-%d", low, high);
            }
            dl.text(track.x + track.w * 0.5f, mid, Align::Centre, TextStyleId::Caption, moved ? p.text1 : p.text3,
                    text);
            std::snprintf(text, sizeof text, "%d%%", depths[i]);
            dl.text(r.right() - 4, mid, Align::Right, TextStyleId::Label, on ? p.text1 : p.text3, text);
        }
    }

    // --- BEAT
    // ---------------------------------------------------------------------------------------------------------
    void buildBeat(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        // The style belongs to the whole kit and is heard while GROOVE is up. A tap brings GROOVE on.
        const bool original = v.style == kOriginal, grooves = v.feel > 0 && ! original;
        caption(dl, ctx, kStyleSegs[0].x, over(kStyleSegs[0]), "KIT STYLE");
        dl.text(kStyleSegs[0].right(), CapMid{over(kStyleSegs[0])}, Align::Right, TextStyleId::Label,
                grooves || original ? p.text1 : p.text3,
                grooves || original ? kStyleHints[static_cast<std::size_t>(v.style)] : std::string_view{"GROOVE OFF"});
        if (const auto* spec = params::find("seq.gen.style"))
            for (int row = 0; row < static_cast<int>(std::size(kStyleSegs)); ++row)
            {
                const int first = row * kStyleRow, column = v.style - first;
                drawPillBar(dl, ctx, kStyleSegs[row],
                            spec->enumLabels.subspan(static_cast<std::size_t>(first), kStyleRow),
                            (grooves || original) && column >= 0 && column < kStyleRow ? column : -1, p.accent);
            }
        for (int i = 0; i < kBeats; ++i)
            buildBeatTile(dl, ctx, v, i, original);
        buildSeedKey(dl, ctx, v, original);
        buildMorph(dl, ctx, v, original);

        const auto section = [&](RectF r, std::string_view name, std::string_view readout, bool lit,
                                 std::span<const std::string_view> items, int chosen, bool shut)
        {
            caption(dl, ctx, r.x, over(r), name);
            dl.text(r.right(), CapMid{over(r)}, Align::Right, TextStyleId::Label, lit ? p.text1 : p.text3, readout);
            drawPillBar(dl, ctx, r, items, chosen, p.accent, true, shut);
        };
        char text[40];
        section(kDeckSeg, "TILES SET",
                original     ? "PICK A STYLE"
                : deck_ == 0 ? "PLAYS AT 0%"
                             : "PLAYS AT 100%",
                ! original, kDeckNames, deck_, original);
        section(kTravelSeg, "AUTO MORPH", v.travel == 0 ? "BY HAND" : "BARS, BOTH WAYS", v.travel != 0 && ! original,
                kTravelNames, v.travel, original);
        const bool part = host_ != nullptr && host_->state().generatePart;
        section(kPartSeg, "CHANGES", part ? v.section : "EVERY VOICE", part, kPartNames, part ? 1 : 0, false);
        if (! v.mine)
            std::snprintf(text, sizeof text, "KIT ALONE");
        else if (v.partsAround == 0)
            std::snprintf(text, sizeof text, "NO STEPS YET");
        else
            std::snprintf(text, sizeof text, "FITS %d TRACK%s", v.partsAround, v.partsAround == 1 ? "" : "S");
        section(kMineSeg, "MY PARTS", text, v.mine && v.partsAround > 0, kOffOnNames, v.mine ? 1 : 0, false);
    }

    // A beat: its name, its kick and snare over the bar, and the ends of MORPH it sits on.
    void buildBeatTile(DrawList& dl, const UiContext& ctx, const GenerateView& v, int i, bool shut) const
    {
        const auto& p = ctx.palette;
        const auto r = beatTile(i);
        const auto& beat = v.beats[static_cast<std::size_t>(i)];
        if (shut) // ORIGINAL has one beat only
            return draw::controlFace(dl, p, r, p.surface1, tk::radiusS);
        const bool a = i == v.beat, b = i == v.nextBeat;
        const bool lit = deck_ == 0 ? a : b;
        draw::controlFace(dl, p, r, lit ? p.accent : p.surface2, tk::radiusS);
        const auto ink = lit ? p.onAccent : p.text1;
        constexpr float kBadge = 22;
        const float room = r.w - 20 - (a && b ? 2 * kBadge + 4 : a || b ? kBadge : 0);
        dl.text(r.x + 10, CapMid{r.y + 15}, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, beat.name, room), ink, beat.name);
        float x = r.right() - 8 - kBadge;
        for (const auto& [on, letter] : {std::pair{b, "B"}, std::pair{a, "A"}})
            if (on)
            {
                dl.fill({x, r.y + 5, kBadge, 20}, lit ? p.onAccent : p.surface3, 3);
                dl.text(x + kBadge * 0.5f, CapMid{r.y + 15}, Align::Centre, TextStyleId::Label,
                        lit ? p.accent : p.text1, letter);
                x -= kBadge + 4;
            }
        constexpr float kGridX = 10, kPitch = 8, kCell = 6, kSnare = 19 * kPx, kKick = 27 * kPx;
        for (int step = 0; step < base::kStepsPerBar; ++step)
        {
            const float left =
                r.x + kGridX + kPitch * static_cast<float>(step) + 2.0f * static_cast<float>(step / 4) / 3;
            const auto cell = [&](float top, unsigned hits)
            {
                const bool on = (hits >> step & 1u) != 0;
                dl.fill({left, r.y + top, kCell, 5 * kPx},
                        on    ? ink
                        : lit ? theme::withOpacity(p.onAccent, 0.22f)
                              : p.surface3,
                        1);
            };
            cell(kSnare, beat.snare);
            cell(kKick, beat.kick);
        }
    }

    // KIT SEED: every tap writes the whole kit another beat. It keeps the last one while a named beat plays.
    void buildSeedKey(DrawList& dl, const UiContext& ctx, const GenerateView& v, bool shut) const
    {
        const auto& p = ctx.palette;
        const auto& r = kSeedKey;
        if (shut)
            return draw::controlFace(dl, p, r, p.surface1, tk::radiusS);
        const int beat = deckBeat(v);
        const bool lit = beat >= kBeats;
        draw::controlFace(dl, p, r, lit ? p.accent : p.surface2, tk::radiusS);
        const float cx = r.x + r.w * 0.5f;
        dl.text(cx, CapMid{r.y + 15}, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, "KIT SEED", r.w - 10),
                lit ? p.onAccent : p.text1, "KIT SEED");
        char text[20];
        const int seed = lit ? beat - kBeats : host_ != nullptr ? host_->state().generateSeed : 0;
        std::snprintf(text, sizeof text, "S%d", seed + 1);
        dl.text(cx, CapMid{r.y + 46}, Align::Centre, TextStyleId::Value, lit ? p.onAccent : p.text2, text);
        constexpr float kDie = 30, kBadge = 22;
        glyph::draw(dl, glyph::Kind::Dice, cx - kDie * 0.5f, r.bottom() - 10 - kDie, kDie, lit ? p.onAccent : p.text2);
        const auto badge = [&](bool on, float x, std::string_view letter)
        {
            if (! on)
                return;
            const RectF b{x, r.bottom() - 28, kBadge, 20};
            dl.fill(b, lit ? p.onAccent : p.surface3, 3);
            dl.text(b.x + b.w * 0.5f, CapMid{b.y + 10}, Align::Centre, TextStyleId::Label, lit ? p.accent : p.text1,
                    letter);
        };
        badge(v.beat >= kBeats, r.x + 5, "A");
        badge(v.nextBeat >= kBeats, r.right() - 5 - kBadge, "B");
    }

    // MORPH: beat A at the left end, beat B at the right one.
    void buildMorph(DrawList& dl, const UiContext& ctx, const GenerateView& v, bool shut) const
    {
        const auto& p = ctx.palette;
        const auto& r = kMorphBar;
        draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
        const float w = kMorphSpan.x1 - kMorphSpan.x0, y = r.bottom() - 17;
        const auto at = [&](int level) { return kMorphSpan.x0 + w * static_cast<float>(level) / 100.0f; };
        const bool live = ! shut && v.feel > 0;
        dl.fill({kMorphSpan.x0, y - 4, w, 8}, p.bg, 3);
        dl.fill({kMorphSpan.x0, y - 4, at(v.morphNow) - kMorphSpan.x0, 8}, live ? p.accent : p.borderStrong, 3);
        if (v.travel != 0 && live) // AUTO MORPH moves it
            dl.fill({at(v.morphNow) - 3, y - 11, 6, 22}, p.playhead, 2);
        else
            dl.fill({at(v.morphNow) - 8, y - 12, 16, 24}, live ? p.text1 : p.text3, 4);
        const CapMid mid{r.y + 17};
        const auto a = v.keeps ? std::string_view{"MY STEPS"} : v.ends[0].name;
        dl.text(kMorphSpan.x0, mid, Align::Left, TextStyleId::Label, live && v.morphNow < 100 ? p.text1 : p.text3, a);
        dl.text(kMorphSpan.x1, mid, Align::Right, TextStyleId::Label, live && v.morphNow > 0 ? p.text1 : p.text3,
                v.ends[1].name);
        char text[20] = "MORPH";
        if (! shut)
            std::snprintf(text, sizeof text, "MORPH %d%%", v.morphNow);
        dl.text(r.x + r.w * 0.5f, mid, Align::Centre, TextStyleId::Label, live ? p.text2 : p.text3, text);
    }

    // --- FEEL
    // ---------------------------------------------------------------------------------------------------------
    void buildFeel(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        const bool original = v.style == kOriginal, grooves = v.feel > 0 && ! original;
        caption(dl, ctx, kPad.x, over(kPad), "ACTIVITY AND POCKET");
        if (const auto* spec = params::find("seq.gen.style"))
            dl.text(kPad.right(), CapMid{over(kPad)}, Align::Right, TextStyleId::Label, p.text2,
                    spec->enumLabels[static_cast<std::size_t>(v.style)]);
        dl.fill(kPad, p.bg, tk::radiusS);
        dl.stroke(kPad, p.border, 1, tk::radiusS);
        for (int i = 1; i < 8; ++i)
            draw::vline(dl, kPad.x + kPad.w * static_cast<float>(i) / 8, kPad.y + 1, kPad.bottom() - 1,
                        i == 4 ? p.borderStrong : p.border);
        for (int i = 1; i < 4; ++i)
            draw::hline(dl, kPad.x + 1, kPad.right() - 1, kPad.y + kPad.h * static_cast<float>(i) / 4,
                        i == 2 ? p.borderStrong : p.border);
        const float midX = kPad.x + kPad.w * 0.5f, midY = kPad.y + kPad.h * 0.5f;
        const float x =
            kPad.x + kPadInset +
            (kPad.w - 2 * kPadInset) * static_cast<float>(v.pocket + kPocketMs) / static_cast<float>(2 * kPocketMs);
        const float y = kPad.y + kPadInset + (kPad.h - 2 * kPadInset) * static_cast<float>(100 - v.activity) / 100.0f;
        dl.fill({x - 1, kPad.y + 1, 2, kPad.h - 2}, p.accent);
        dl.fill({kPad.x + 1, y - 1, kPad.w - 2, 2}, p.accent);
        char text[40];
        plateLabel(dl, ctx, midX, kPad.y + 18, Align::Centre, p.text2, "BUSIER");
        plateLabel(dl, ctx, midX, kPad.bottom() - 18, Align::Centre, p.text2, "THINNER");
        plateLabel(dl, ctx, kPad.x + 12, midY, Align::Left, p.text2, "PUSH");
        plateLabel(dl, ctx, kPad.right() - 12, midY, Align::Right, p.text2, "LATE");
        std::snprintf(text, sizeof text, "ACTIVITY %d%%", v.activity);
        plateLabel(dl, ctx, kPad.x + 12, kPad.y + 18, Align::Left, p.text1, text);
        std::snprintf(text, sizeof text, "POCKET %+d ms", v.pocket);
        plateLabel(dl, ctx, kPad.right() - 12, kPad.y + 18, Align::Right, p.text1, text);
        drawCircleFill(dl, x, y, 13, p.accent);
        drawCircleFill(dl, x, y, 5, p.onAccent);

        caption(dl, ctx, kGrooveSeg.x, over(kGrooveSeg), "GROOVE");
        std::snprintf(text, sizeof text, "%d%%", v.feel);
        dl.text(kGrooveSeg.right(), CapMid{over(kGrooveSeg)}, Align::Right, TextStyleId::Label,
                grooves ? p.text1 : p.text3,
                grooves    ? text
                : original ? "PICK A STYLE"
                           : "OFF");
        drawPillBar(dl, ctx, kGrooveSeg, kQuarterNames, ! original && v.feel % 25 == 0 ? v.feel / 25 : -1);

        caption(dl, ctx, kRollSeg.x, over(kRollSeg), "FUNKY ROLL");
        if (v.burst == 0)
            std::snprintf(text, sizeof text, "OFF");
        else if (v.legacyBurst)
            std::snprintf(text, sizeof text, "%d%%  LEGACY", v.burst);
        else if (v.route == 1 || v.frozen)
            std::snprintf(text, sizeof text, "%d%%  %s", v.burst, v.frozen ? "FROZEN" : "OFF IN GATE");
        else if (v.single)
            std::snprintf(text, sizeof text, "%d%%  STAYS SINGLE", v.burst);
        else
            std::snprintf(text, sizeof text, "%d%%  %d ROLL%s", v.burst, v.rollCount, v.rollCount == 1 ? "" : "S");
        dl.text(kRollSeg.right(), CapMid{over(kRollSeg)}, Align::Right, TextStyleId::Label,
                v.rollCount > 0 ? p.mod : p.text3, text);
        drawPillBar(dl, ctx, kRollSeg, kQuarterNames, v.burst % 25 == 0 ? v.burst / 25 : -1, p.accent);

        caption(dl, ctx, kCountSeg.x, over(kCountSeg), "MOST HITS IN A ROLL");
        drawPillBar(dl, ctx, kCountSeg, kCountNames, v.maxCount - 1, p.accent);

        const int pins = std::popcount(static_cast<unsigned>(v.pins)),
                  rests = std::popcount(static_cast<unsigned>(v.rests));
        caption(dl, ctx, kClearPins.x, over(kClearPins), "FIXED STEPS");
        if (v.drums)
            std::snprintf(text, sizeof text, "OFF IN DRUM MACHINE");
        else if (pins + rests == 0)
            std::snprintf(text, sizeof text, "TAP A STEP");
        else
            std::snprintf(text, sizeof text, "%d PIN%s  %d REST%s", pins, pins == 1 ? "" : "S", rests,
                          rests == 1 ? "" : "S");
        dl.text(kClearPins.right(), CapMid{over(kClearPins)}, Align::Right, TextStyleId::Label,
                pins + rests > 0 ? p.text1 : p.text3, text);
        Button::draw(dl, ctx, kClearPins, {"CLEAR PINS", ButtonStyle::Plain, pins + rests == 0, pressed_ == PressPins});
    }

    // --- KIT
    // ----------------------------------------------------------------------------------------------------------
    void buildKit(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        if (v.drums)
            return buildDrums(dl, ctx, v);
        const auto& p = ctx.palette;
        caption(dl, ctx, roleTile(0).x, over(roleTile(0)), "THIS TRACK PLAYS");
        char text[64];
        if (v.kit == 1 && v.roleName.empty() && ! v.kitCell)
            std::snprintf(text, sizeof text, "Unknown sample: pick a role");
        else
            std::snprintf(text, sizeof text, "%d LINKED", v.linked);
        dl.text(kPage.right() - 14, CapMid{over(roleTile(0))}, Align::Right, TextStyleId::Label, p.text2, text);
        if (const auto* spec = params::find("seq.gen.kit"))
            for (int i = 0; i < static_cast<int>(spec->enumLabels.size()); ++i)
                drawChoice(dl, ctx, roleTile(i), spec->enumLabels[static_cast<std::size_t>(i)], i == v.kit);

        caption(dl, ctx, kBeatSeg.x, over(kBeatSeg), "BEAT");
        drawPillBar(dl, ctx, kBeatSeg, kBeatNames, v.kit != 0 && ! v.kitCell ? 0 : 1, p.accent);
        Button::draw(dl, ctx, linkKey(v), {v.drumsFit ? "LINK GEN" : "LINK ACTIVE GEN", ButtonStyle::Plain});
        Button::draw(dl, ctx, unlinkKey(v), {"UNLINK ALL", ButtonStyle::Plain, v.linked == 0});
        if (v.drumsFit)
            lampKey(dl, ctx, kDrumsKey, "DRUM MACHINE", false);

        caption(dl, ctx, listenTile(0).x, over(listenTile(0)), "LISTEN TO");
        const bool melodic = v.melodic();
        if (melodic)
            std::snprintf(text, sizeof text, "THE WHOLE KIT");
        else if (v.listen == 0)
            std::snprintf(text, sizeof text, "THE LINKED KIT");
        else
            std::snprintf(text, sizeof text, "TRACK %d", v.listen);
        dl.text(kPage.right() - 14, CapMid{over(listenTile(0))}, Align::Right, TextStyleId::Label,
                v.listen && ! melodic ? p.text1 : p.text2, text);
        const int self = host_ != nullptr ? host_->state().selectedTrack : 1;
        for (int i = 0; i < base::kTracks; ++i)
        {
            char number[8];
            std::snprintf(number, sizeof number, "%d", i + 1);
            // A track that runs its own generator cannot lead: only programmed steps can be followed.
            const bool shut = melodic || i + 1 == self ||
                              (v.listen != i + 1 && host_ != nullptr && trackFlag(*host_, "seq.gen.on", i + 1));
            drawChoice(dl, ctx, listenTile(i), number, v.listen == i + 1, shut);
        }
        drawPillBar(dl, ctx, kRelationSeg, kRelations, v.relation, p.accent, true, melodic);
        std::snprintf(text, sizeof text, "%d%%", v.response);
        touchBar(dl, ctx, kResponseBar, wholeSpan(kResponseBar), "RESPONSE", text, v.response, ! v.fixed && ! melodic);
    }

    static void lampKey(DrawList& dl, const UiContext& ctx, RectF r, std::string_view label, bool on, bool shut = false)
    {
        const auto& p = ctx.palette;
        draw::controlFace(dl, p, r, shut ? p.surface1 : on ? p.accentWeak : p.surface2, tk::radiusS, on);
        draw::toggleLamp(dl, p, {r.x + 16, r.y + r.h * 0.5f - 6, 22, 12}, on, p.accent, shut);
        dl.text(r.x + 50, CapMid{r.y + r.h * 0.5f}, Align::Left, TextStyleId::Label, shut ? p.text3 : p.text1, label);
    }

    // DRUM MACHINE: the kit's drums on the notes of one instrument.
    void buildDrums(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        const auto* view = host_ != nullptr ? host_->viewAs<GenerateDrumsView>("generate.drums") : nullptr;
        char text[64];
        caption(dl, ctx, drumTile(0).x, over(drumTile(0)), "DRUM MACHINE");
        if (view != nullptr)
        {
            if (view->plugin.empty())
                std::snprintf(text, sizeof text, "PLAYS MIDI CHANNEL %d", view->channel);
            else
                std::snprintf(text, sizeof text, "PLAYS %.*s",
                              static_cast<int>(std::min<std::size_t>(view->plugin.size(), 40)), view->plugin.data());
            dl.text(kPage.right() - 14, CapMid{over(drumTile(0))}, Align::Right, TextStyleId::Label, p.text2, text);
            const int step = v.playStep - 1 - shownBar() * base::kStepsPerBar;
            for (int d = 0; d < kDrums; ++d)
                buildDrumTile(dl, ctx, drumTile(d), view->drums[static_cast<std::size_t>(d)], d == v.drum,
                              (v.drumsOff >> d & 1) != 0, v.playStep > 0 ? step : -1);
        }
        const bool rests = (v.drumsOff >> v.drum & 1) != 0;
        std::snprintf(text, sizeof text, "%.*s %s", static_cast<int>(v.drumName.size()), v.drumName.data(),
                      rests ? "OFF" : "ON");
        lampKey(dl, ctx, kDrumOnKey, text, ! rests && v.drumNote >= 0, v.drumNote < 0);

        for (int side = 0; side < 2; ++side)
            plusMinus(dl, p, drumNoteKey(side), side == 1, false);
        const float mid = kDrumNote.x + kDrumNote.w * 0.5f;
        std::snprintf(text, sizeof text, "%.*s NOTE", static_cast<int>(v.drumName.size()), v.drumName.data());
        dl.text(mid, CapMid{kDrumNote.y + 13}, Align::Centre, TextStyleId::Caption, p.text2, text);
        if (v.drumNote >= 0)
            std::snprintf(text, sizeof text, "%s  %d", PianoRoll::noteName(v.drumNote).data(), v.drumNote);
        else
            std::snprintf(text, sizeof text, "NO NOTE");
        dl.text(mid, CapMid{kDrumNote.y + 35}, Align::Centre,
                v.drumNote >= 0 ? TextStyleId::ValueS : TextStyleId::Label, v.drumNote >= 0 ? p.text1 : p.text2, text);
        drawChoice(dl, ctx, kDrumAuto, "AUTO", host_ != nullptr && autoNote(v));
        drawPillBar(dl, ctx, kPercSeg, kPercNames, v.kitCell ? 1 : 0, p.accent);
        lampKey(dl, ctx, kDrumsKey, "DRUM MACHINE", true);
    }

    // A drum: its name and note, what the instrument calls it, and its bar. One the instrument does not have, or that
    // is off, is an outline.
    static void buildDrumTile(DrawList& dl, const UiContext& ctx, RectF r, const GenerateDrumsView::Drum& drum,
                              bool chosen, bool off, int playing)
    {
        const auto& p = ctx.palette;
        const bool plays = ! off && drum.note >= 0;
        const bool lit = chosen && plays;
        if (plays)
            draw::controlFace(dl, p, r, lit ? p.accent : p.surface2, tk::radiusS);
        else
            dl.stroke({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, chosen ? p.accent : p.borderStrong, chosen ? 3.0f : 1.5f,
                      tk::radiusS);
        const auto ink = lit ? p.onAccent : plays ? p.text1 : p.text3, dim = lit ? p.onAccent : p.text2;
        dl.text(r.x + 10, CapMid{r.y + 16}, Align::Left, TextStyleId::Label, ink, drum.name);
        char text[12];
        if (drum.note >= 0)
        {
            std::snprintf(text, sizeof text, "%d", drum.note);
            dl.text(r.right() - 10, CapMid{r.y + 16}, Align::Right, TextStyleId::Label, plays ? dim : p.text3, text);
        }
        const auto line = drum.note < 0          ? std::string_view{"NO NOTE"}
                          : off                  ? std::string_view{"OFF"}
                          : ! drum.sound.empty() ? drum.sound
                                                 : PianoRoll::noteName(drum.note);
        dl.text(r.x + 10, CapMid{r.y + 37}, Align::Left, TextStyleId::Caption, plays ? dim : p.text3, line);
        if (! plays)
            return;
        constexpr float kPitch = 11.6f, kCell = 9.6f, kHeight = 12 * kPx;
        for (int step = 0; step < base::kStepsPerBar; ++step)
        {
            const float x = r.x + 10 + kPitch * static_cast<float>(step) + 2.0f * static_cast<float>(step / 4);
            const bool hit = (drum.notes >> step & 1u) != 0;
            const float y = r.y + 33 * kPx;
            dl.fill({x, y, kCell, kHeight}, hit ? ink : lit ? theme::withOpacity(p.onAccent, 0.22f) : p.surface3, 1);
            if ((drum.rolls >> step & 1u) != 0)
                dl.fill({x + 2, y + kHeight - 7, kCell - 4, 4}, lit ? p.accent : p.surface2, 1);
            if (step == playing)
                dl.fill({x, y + kHeight + 2 * kPx, kCell, 2 * kPx}, lit ? p.onAccent : p.playhead, 1);
        }
    }

    // --- NOTES
    // --------------------------------------------------------------------------------------------------------
    void buildNotes(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        if (! v.melodic())
            return buildVoiceChoice(dl, ctx, v);
        drawPillBar(dl, ctx, kVoiceSeg, kVoiceNames, voiceOf(v), p.accent);
        stepper(dl, ctx, kKeyStep, "seq.gen.key", "KEY");
        stepper(dl, ctx, kScaleStep, "seq.gen.scale", "SCALE");

        const auto* view = host_ != nullptr ? host_->viewAs<GenerateNotesView>("generate.notes") : nullptr;
        static const GenerateNotesView kNone{};
        const auto& notes = view != nullptr ? *view : kNone;
        const auto* degrees = params::find(kChordKeys[0]);
        const auto labels = degrees != nullptr ? degrees->enumLabels : std::span<const std::string_view>{};
        const auto degreeOf = [&](int bar)
        { return std::clamp(ownValue(kChordKeys[bar]), 0, std::max(0, static_cast<int>(labels.size()) - 1)); };
        char text[24];
        for (int bar = 0; bar < kPhraseBars; ++bar)
        {
            const auto r = chordTile(bar);
            const bool lit = bar == chordBar_;
            draw::controlFace(dl, p, r, lit ? p.accent : p.surface2, tk::radiusS);
            const auto dim = lit ? p.onAccent : p.text2;
            std::snprintf(text, sizeof text, "BAR %d", bar + 1);
            dl.text(r.x + 10, CapMid{r.y + 14}, Align::Left, TextStyleId::Caption, dim, text);
            if (! labels.empty())
                dl.text(r.right() - 10, CapMid{r.y + 14}, Align::Right, TextStyleId::Caption, dim,
                        labels[static_cast<std::size_t>(degreeOf(bar))]);
            const std::string_view name = notes.chords[static_cast<std::size_t>(bar)].data();
            dl.text(r.x + r.w * 0.5f, CapMid{r.y + 38}, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label, TextStyleId::Caption}, name,
                             r.w - 12),
                    lit ? p.onAccent : p.text1, name);
            const RectF line{r.x + 8, r.bottom() - 8, r.w - 16, 4};
            if (bar == notes.playing)
                dl.fill(line, lit ? p.onAccent : p.playhead, 2);
            else if (notes.playing < 0 && bar == notes.bar) // at rest: the chord of the notes below
                dl.fill(line, dim, 2);
        }
        if (! labels.empty())
            drawPillBar(dl, ctx, kDegreeSeg, labels, degreeOf(chordBar_), p.accent);
        buildNoteRoll(dl, ctx, v, notes, liveInk);

        const auto rows = noteRows(v);
        for (int i = 0; i < rows.count; ++i)
            if (const auto& row = rows.at(i); row.drag)
                percentBar(dl, ctx, rows.rect(i), wholeSpan(rows.rect(i)), row.label, ownValue(row.key));
            else
                stepper(dl, ctx, rows.rect(i), row.key, row.label, ! row.live);
    }

    // A value between its two keys. The knob turns the same parameter.
    void stepper(DrawList& dl, const UiContext& ctx, RectF r, std::string_view key, std::string_view label,
                 bool shut = false) const
    {
        const auto& p = ctx.palette;
        const auto* spec = params::find(key);
        if (spec == nullptr)
            return;
        const int value = ownValue(key);
        char number[12];
        std::string_view text = number;
        if (value >= 0 && static_cast<std::size_t>(value) < spec->enumLabels.size())
            text = spec->enumLabels[static_cast<std::size_t>(value)];
        else
        {
            std::snprintf(number, sizeof number, value != 0 ? "%+d" : "%d", value);
            text = number;
        }
        const float mid = r.x + r.w * 0.5f, room = r.w - 2 * stepKey(r, 0).w - 8;
        const float centre = r.y + r.h * 0.5f;
        dl.text(mid, CapMid{centre - 12}, Align::Centre, TextStyleId::Caption, shut ? p.text3 : p.text2, label);
        dl.text(mid, CapMid{centre + 9}, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label, TextStyleId::Caption}, text, room),
                shut ? p.text3 : p.text1, text);
        const bool round = goesRound(key);
        for (int side = 0; side < 2; ++side)
            plusMinus(dl, p, stepKey(r, side), side == 1,
                      shut || (! round && value == static_cast<int>(side == 0 ? spec->minValue : spec->maxValue)));
    }

    // The bar on show: the part's notes over the notes of its chord, whose root is the brightest line.
    void buildNoteRoll(DrawList& dl, const UiContext& ctx, const GenerateView& v, const GenerateNotesView& notes,
                       std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        const auto& r = kNoteRoll;
        dl.fill(r, p.bg, tk::radiusS);
        constexpr float kNames = 44;
        constexpr int kOctave = 12, kAir = 1;
        const auto played = std::span{notes.notes}.first(static_cast<std::size_t>(notes.count));
        if (played.empty())
        {
            dl.stroke(r, p.border, 1, tk::radiusS);
            const std::string_view why = notes.noted ? "NO NOTES IN THIS BAR" : "THIS TRACK TYPE PLAYS NO NOTES";
            return dl.text(r.x + r.w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Label, p.text2, why);
        }
        int low = played.front().key, high = low;
        for (const auto& note : played)
        {
            low = std::min(low, note.key);
            high = std::max(high, note.key);
        }
        low -= kAir;
        high += kAir;
        if (const int more = kOctave - (high - low); more > 0) // at least an octave, so a small line looks small
        {
            low -= more / 2;
            high += more - more / 2;
        }
        const float rowH = (r.h - 4) / static_cast<float>(high - low + 1);
        const float left = r.x + kNames, cell = (r.right() - 4 - left) / static_cast<float>(base::kStepsPerBar);
        const auto top = [&](int key) { return r.y + 2 + rowH * static_cast<float>(high - key); };
        float named = r.bottom() + tk::radiusM;
        for (int key = low; key <= high; ++key)
        {
            const int pitch = ((key % kOctave) + kOctave) % kOctave;
            if ((notes.tones >> pitch & 1u) == 0)
                continue;
            const bool root = pitch == notes.root;
            dl.fill({left, top(key), r.right() - 4 - left, rowH}, theme::withOpacity(p.text2, root ? 0.36f : 0.17f));
            constexpr float kLine = 16;
            const float mid = top(key) + rowH * 0.5f;
            if (root && key >= 0 && named - mid >= kLine && mid - kLine * 0.5f >= r.y)
            {
                dl.text(r.x + 8, CapMid{mid}, Align::Left, TextStyleId::Caption, p.text2, PianoRoll::noteName(key));
                named = mid;
            }
        }
        for (int step = 0; step <= base::kStepsPerBar; step += 4)
            draw::vline(dl, left + cell * static_cast<float>(step), r.y + 2, r.bottom() - 2, p.border);
        const int playing = v.playStep - 1 - shownBar() * base::kStepsPerBar;
        if (v.playStep > 0 && playing >= 0 && playing < base::kStepsPerBar)
            dl.fill({left + cell * static_cast<float>(playing), r.y + 2, cell, r.h - 4},
                    theme::withOpacity(p.playhead, 0.35f));
        for (const auto& note : played)
        {
            const float tall = std::max(4.0f, rowH - 1);
            dl.fill({left + cell * note.start + 1, top(note.key) + (rowH - tall) * 0.5f,
                     std::max(5.0f, cell * note.length - 2), tall},
                    liveInk, std::min(3.0f, tall * 0.5f));
        }
        dl.stroke(r, p.border, 1, tk::radiusS);
    }

    // The melodic mode starts here: which part of the kit the track is to play.
    void buildVoiceChoice(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        caption(dl, ctx, voiceTile(0).x, over(voiceTile(0)), "THIS TRACK PLAYS NOTES");
        const auto* spec = params::find("seq.gen.kit");
        const auto now = v.drums ? std::string_view{"DRUM MACHINE"}
                         : v.kit != 0 && spec != nullptr && static_cast<std::size_t>(v.kit) < spec->enumLabels.size()
                             ? spec->enumLabels[static_cast<std::size_t>(v.kit)]
                             : std::string_view{};
        if (! now.empty())
        {
            char text[40];
            std::snprintf(text, sizeof text, "%.*s NOW", static_cast<int>(now.size()), now.data());
            dl.text(kPage.right() - 14, CapMid{over(voiceTile(0))}, Align::Right, TextStyleId::Label, p.text2, text);
        }
        struct Mark
        {
            std::int8_t step, row, length;
        };
        static constexpr std::array<std::array<Mark, 9>, kVoices> kPictures{{
            {{{0, 5, 3}, {3, 5, 2}, {6, 3, 2}, {8, 5, 3}, {11, 5, 1}, {13, 4, 1}, {14, 3, 2}, {}, {}}},
            {{{0, 3, 2}, {2, 2, 1}, {4, 1, 3}, {7, 2, 1}, {8, 0, 4}, {12, 1, 2}, {14, 3, 2}, {}, {}}},
            {{{0, 1, 6}, {0, 3, 6}, {0, 5, 6}, {7, 0, 3}, {7, 2, 3}, {7, 4, 3}, {11, 1, 5}, {11, 3, 5}, {11, 4, 5}}},
            {{{2, 5, 1}, {3, 5, 1}, {6, 5, 1}, {7, 5, 1}, {10, 5, 1}, {11, 5, 1}, {14, 1, 1}, {15, 5, 1}, {}}},
        }};
        for (int i = 0; i < kVoices; ++i)
        {
            const auto r = voiceTile(i);
            draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
            const float mid = r.x + r.w * 0.5f;
            dl.text(mid, CapMid{r.y + 26}, Align::Centre, TextStyleId::ValueS, p.text1,
                    kVoiceNames[static_cast<std::size_t>(i) + 1]);
            const RectF picture{r.x + 20, r.y + 52, r.w - 40, r.h - 124};
            dl.fill(picture, p.bg, tk::radiusXs);
            const float w = (picture.w - 16) / static_cast<float>(base::kStepsPerBar), h = (picture.h - 12) / 6;
            for (const auto& mark : kPictures[static_cast<std::size_t>(i)])
                if (mark.length > 0)
                    dl.fill({picture.x + 8 + w * static_cast<float>(mark.step),
                             picture.y + 7 + h * static_cast<float>(mark.row), w * static_cast<float>(mark.length) - 3,
                             h - 3},
                            p.accent, 2);
            for (int line = 0; line < 2; ++line)
                dl.text(mid, CapMid{r.bottom() - 48 + 24.0f * static_cast<float>(line)}, Align::Centre,
                        TextStyleId::Label, p.text2, kVoiceHints[i][line]);
        }
        dl.text(kPage.x + kPage.w * 0.5f, CapMid{(voiceTile(0).bottom() + kPage.bottom()) * 0.5f}, Align::Centre,
                TextStyleId::Label, p.text2, "THEY PLAY THE KIT'S STYLE AND BEAT, IN ONE KEY");
    }

    // --- TRACKS
    // -------------------------------------------------------------------------------------------------------
    void buildTracks(DrawList& dl, const UiContext& ctx, const GenerateControls& v) const
    {
        const auto& p = ctx.palette;
        drawPillBar(dl, ctx, kBankSeg, kBanks, bank_, p.accent);
        const auto* view = host_ != nullptr ? host_->viewAs<GenerateKitView>("generate.kit") : nullptr;
        const bool held = v.performance == 3;
        dl.text(250, CapMid{kBankSeg.y + kBankSeg.h * 0.5f}, Align::Left, TextStyleId::Label, held ? p.accent : p.text1,
                held                   ? "BAR HELD: MUTES STAY LIVE"
                : view && view->played ? "LAST BAR PLAYED"
                                       : "SOURCE STEPS");
        dl.text(kChanceX + kChanceW * 0.5f, CapMid{kBankSeg.y + kBankSeg.h * 0.5f}, Align::Centre, TextStyleId::Label,
                p.text2, "CHANCE");
        if (view == nullptr)
            return;
        for (int r = 0; r < kBankRows; ++r)
        {
            const auto row = kitRow(r);
            const auto i = static_cast<std::size_t>(bank_ * kBankRows + r);
            const int t = static_cast<int>(i) + 1;
            const auto ink = padInk(*host_, t);
            const bool chosen = host_->state().selectedTrack == t;
            const CapMid mid{row.y + row.h * 0.5f};
            dl.fill(row, chosen ? p.surface3 : p.surface1, 4);
            drawChoice(dl, ctx, {16, row.y, 76, row.h}, view->muted[i] ? "OFF" : "M", view->muted[i]);
            char text[40];
            const auto name = view->names[i];
            std::snprintf(text, sizeof text, "%02d %.*s", t, static_cast<int>(name.size()), name.data());
            dl.text(100, mid, Align::Left, TextStyleId::Label, ink, text);
            dl.text(282, mid, Align::Centre, TextStyleId::Caption, p.text2,
                    ! view->enabled[i] ? "STEP"
                    : view->keeps[i]   ? "MINE"
                                       : "GEN");
            for (int s = 0; s < base::kStepsPerBar; ++s)
            {
                const float x = kTrackStepX + kTrackStepW * static_cast<float>(s);
                const bool hit = (view->notes[i] & (1u << s)) != 0;
                dl.fill({x, row.y + 2 * kPx, 47, row.h - 4 * kPx}, hit ? ink : s % 4 == 0 ? p.surface3 : p.bg, 3);
                if (view->rolls[i] & (1u << s))
                    dl.fill({x + 5, row.bottom() - 13, 37, 6}, p.bg, 2);
            }
            std::snprintf(text, sizeof text, "%d%%", view->chance[i]);
            dl.fill({kChanceX, row.bottom() - 7, kChanceW * static_cast<float>(view->chance[i]) / 100.0f, 4}, ink);
            dl.text(kChanceX + kChanceW * 0.5f, CapMid{row.y + 18}, Align::Centre, TextStyleId::Label, p.text1, text);
        }
    }

    // --- JAM
    // ----------------------------------------------------------------------------------------------------------
    void buildJam(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        const bool held = v.performance == 3;
        // FIXED repeats one bar: its shapes stay readable, and a tap moves the track to REACT.
        const bool live = v.phraseLive() && ! held;
        for (int bar = 0; bar < kPhraseBars; ++bar)
        {
            const auto top = shapeTile(bar, 0);
            const bool now = v.phraseLive() && v.currentBar == bar;
            char text[12];
            std::snprintf(text, sizeof text, "BAR %d", bar + 1);
            dl.text(top.x + top.w * 0.5f, CapMid{over(top)}, Align::Centre, TextStyleId::Label, now ? p.text1 : p.text2,
                    text);
            if (now)
                dl.fill({top.x, top.y - 3 * kPx, top.w, 2 * kPx}, p.playhead, 1);
            for (int shape = 0; shape < kPhraseBars; ++shape)
            {
                const auto r = shapeTile(bar, shape);
                const bool chosen = ((v.phrase >> (2 * bar)) & 3) == shape;
                const bool lit = chosen && live;
                draw::controlFace(dl, p, r, lit ? p.accent : chosen ? p.surface3 : p.surface2, tk::radiusS);
                dl.text(r.x + r.w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre,
                        fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, kShapeNames[shape], r.w - 10),
                        lit      ? p.onAccent
                        : chosen ? p.text1
                                 : p.text3,
                        kShapeNames[shape]);
            }
        }
        percentBar(dl, ctx, kBalanceBar, barSpan(kBalanceBar), "BALANCE", v.balance, ! held);

        const bool filling = v.performance == 1 || v.performance == 2;
        drawChoice(dl, ctx, kFillKey,
                   v.performance == 1   ? "FILL QUEUED"
                   : v.performance == 2 ? "FILLING"
                                        : "FILL",
                   filling, held);
        drawChoice(dl, ctx, kCatchKey, held ? "RELEASE BAR" : "CATCH BAR", held);
        drawPillBar(dl, ctx, kHoldSeg, kHoldNames, latch_ ? 1 : 0, p.accent, true, held);
        for (int i = 0; i < static_cast<int>(std::size(kJamNames)); ++i)
            drawChoice(dl, ctx, jamKey(i), kJamNames[i], gesture(v) == i + 1, held);
        percentBar(dl, ctx, kRollStrip, barSpan(kRollStrip), "ROLL", ribbon(v));
    }

    void buildStepStrip(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kStepPanel, tk::radiusM);

        const int bar = shownBar();
        const int first = bar * base::kStepsPerBar;
        const int bars = base::barCount(v.patternLength);

        // Left bar tag + legend
        draw::controlFace(dl, p, kBarTag, pressed_ == PressBar ? p.surface3 : p.surface2, tk::radiusS);
        char barTxt[32];
        if (bars > 1)
            std::snprintf(barTxt, sizeof barTxt, "BAR %d/%d", bar + 1, bars);
        else
            std::snprintf(barTxt, sizeof barTxt, "BAR 1");
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid{kBarTag.y + 14}, Align::Centre, TextStyleId::Caption, p.text1,
                barTxt);
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid{kBarTag.y + 35}, Align::Centre, TextStyleId::Caption, p.text3,
                pinsSteps(v) ? "PINS" : "STORED");
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid{kBarTag.y + 54}, Align::Centre, TextStyleId::Caption, liveInk,
                v.outputLabel());

        // 16 step columns
        for (int i = 0; i < base::kStepsPerBar; ++i)
        {
            const int s = first + i;
            const auto su = static_cast<std::size_t>(std::clamp(s, 0, base::kStepsPerPattern - 1));
            const RectF r = stepCellRect(i);
            const bool inside = v.editable(s);
            const bool st = inside && v.stored[su];
            const bool out = inside && v.output[su];
            const bool gated = inside && v.gated[su];
            const int vel = inside ? v.stepVel[su] : 0;
            const int burst = inside ? v.stepBurst[su] : 0;
            const bool playing = v.playStep > 0 && v.playStep - 1 == s;
            const bool beat = (i % 4) == 0;

            if (! inside)
            {
                char label[8];
                std::snprintf(label, sizeof label, "%d", i + 1);
                dl.text(r.x + r.w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Caption,
                        theme::withOpacity(p.text3, 0.50f), label);
                continue;
            }
            dl.fill(r, p.bg, tk::radiusXs);
            if (playing)
                dl.stroke(r, p.playhead, 2.0f, tk::radiusXs);
            else
                dl.stroke(r, beat ? p.borderStrong : p.border, 1.0f, tk::radiusXs);

            const auto bit = 1 << ((s - v.loopStart) % base::kStepsPerBar);
            // Step number + burst badge
            char num[8];
            std::snprintf(num, sizeof num, "%d", i + 1);
            dl.text(r.x + 6, CapMid{r.y + 11}, Align::Left, TextStyleId::Caption, beat ? p.text1 : p.text3, num);
            if (burst >= 2)
            {
                char bx[8];
                std::snprintf(bx, sizeof bx, "\xC3\x97%d", burst);
                dl.text(r.right() - 5, CapMid{r.y + 11}, Align::Right, TextStyleId::Caption, p.mod, bx);
            }

            // Middle slot: the STORED trigger, or on FEEL and JAM the step's pin
            const RectF stBox{r.x + 5, r.y + 14 * kPx, r.w - 10, 9 * kPx};
            const bool pins = pinsSteps(v);
            const bool pinned = pins && (v.pins & bit) != 0, rested = pins && (v.rests & bit) != 0;
            if (pinned || rested)
            {
                dl.fill(stBox, pinned ? p.accent : p.bg, 2);
                if (rested)
                    dl.stroke(stBox, p.warn, 1.5f, 2);
                dl.text(r.x + r.w * 0.5f, CapMid{stBox.y + stBox.h * 0.5f}, Align::Centre, TextStyleId::Caption,
                        pinned ? p.onAccent : p.warn, pinned ? "PIN" : "REST");
            }
            else if (pins)
                dl.stroke(stBox, p.border, 1.0f, 2);
            else
                dl.fill(stBox, st && ! v.param[su] ? p.text2 : p.surface2, 2);
            if (! pins && v.param[su])
            {
                dl.stroke(stBox, p.text2, 1.0f, 2);
                drawCircleFill(dl, r.x + r.w * 0.5f, stBox.y + stBox.h * 0.5f, 3, p.text2);
            }
            if (! pins && (v.added[su] || gated))
            {
                // Keep both digits of the step number and the full repeat count clear.
                const float x = r.x + (v.param[su] ? 16.0f : r.w * 0.5f);
                const float y = stBox.y + stBox.h * 0.5f;
                if (gated && ! v.param[su])
                    dl.fill({x - 8, y - 5, 16, 10}, p.bg, 2);
                dl.fill({x - 5, y - 1, 10, 2}, gated ? p.warn : p.accent);
                if (! gated)
                    dl.fill({x - 1, y - 5, 2, 10}, p.accent);
            }

            // Bottom slot: ROUTED OUTPUT hit (velocity-scaled height)
            const RectF outBox{r.x + 5, r.y + 25 * kPx, r.w - 10, 13 * kPx};
            dl.fill(outBox, p.surface2, 2);
            if (out)
            {
                const float frac = 0.15f + 0.85f * static_cast<float>(vel) / 127.0f;
                const float fh = outBox.h * frac;
                dl.fill({outBox.x, outBox.bottom() - fh, outBox.w, fh}, liveInk, 2);
                if ((v.groove || v.feel != 0) && v.stepTiming[su] != 0)
                {
                    // Centre is on time. A white tick shows the direction and size of the generator's timing.
                    const float mid = outBox.x + outBox.w * 0.5f;
                    const float shift = static_cast<float>(v.stepTiming[su]) / GenerateView::kDriftUnits;
                    const float dx = std::clamp(shift * outBox.w * 3.0f, -23.0f, 23.0f);
                    dl.fill({mid - 1, outBox.y + 4, 2, outBox.h - 8}, p.bg, 1);
                    dl.fill({mid + dx - 2, outBox.y + 4, 4, outBox.h - 8}, p.text1, 1);
                }
                if (burst >= 2)
                    dl.fill({outBox.x, outBox.y, outBox.w, 3}, p.mod, 1);
            }
            else if (gated)
            {
                dl.stroke(outBox, p.warn, 1.5f, 2);
                draw::hline(dl, outBox.x + 8, outBox.right() - 8, outBox.y + outBox.h * 0.5f, p.warn);
            }
        }
    }

    // --- touch
    // --------------------------------------------------------------------------------------------------------
    void setPercent(std::string_view key, float value)
    {
        const ParamSource::ParamEdit edit{key, value};
        host_->values().setParams(host_->state().trackScope(), {&edit, 1}, dragGesture_);
    }

    void rotateWheel(float x, float y, int current)
    {
        const float dx = x - kWheelCx, dy = y - kWheelCy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= kWheelHubR + 4.0f || dist > kWheelOuterR + 18.0f)
            return;
        float angle = std::atan2(dy, dx) + kHalfPi;
        if (angle < 0.0f)
            angle += kTwoPi;
        const int step = static_cast<int>(std::lround(angle / kTwoPi * static_cast<float>(dragSteps_))) % dragSteps_;
        if (step != current)
            setPercent("seq.gen.rotate", static_cast<float>(step));
    }

    void beginDrag(Drag kind, const GenerateControls& v, float x, float y, int index = 0)
    {
        drag_ = kind;
        dragIndex_ = index;
        claimTarget(v);
        dragTo(x, y);
    }
    // What a drag or the selector holds: one undo step on this track of this project.
    void claimTarget(const GenerateControls& v)
    {
        dragGesture_ = ParamSource::nextGesture();
        dragScope_ = host_->state().patternTrackScope();
        dragProject_ = v.projectGeneration;
        dragPopup_ = host_->state().popupSerial;
    }
    bool sameTarget(const GenerateControls& v) const
    {
        return dragScope_ == host_->state().patternTrackScope() && dragProject_ == v.projectGeneration &&
               dragPopup_ == host_->state().popupSerial;
    }

    void dragTo(float x, float y)
    {
        const auto v = currentControls();
        if (! sameTarget(v))
        {
            cancelInlineEdit();
            return;
        }
        const auto percent = [](float at) { return std::round(std::clamp(at, 0.0f, 1.0f) * 100.0f); };
        const auto along = [&](BarSpan s) { return percent((x - s.x0) / (s.x1 - s.x0)); };
        switch (drag_)
        {
        case Drag::Wheel:
            rotateWheel(x, y, v.rotate);
            break;
        case Drag::Pad:
        {
            const float across = std::clamp((x - kPad.x - kPadInset) / (kPad.w - 2 * kPadInset), 0.0f, 1.0f);
            const ParamSource::ParamEdit edits[] = {
                {"seq.gen.pocket",
                 std::round(across * static_cast<float>(2 * kPocketMs)) - static_cast<float>(kPocketMs)},
                {"seq.gen.activity", percent((kPad.bottom() - kPadInset - y) / (kPad.h - 2 * kPadInset))}};
            host_->values().setParams(host_->state().trackScope(), edits, dragGesture_);
            break;
        }
        case Drag::Morph:
            setPercent("seq.gen.morph", along(kMorphSpan));
            break;
        case Drag::Depth:
            setPercent(kDepthKeys[dragIndex_], along(jackSpan(dragIndex_)));
            break;
        case Drag::Woggle:
            setPercent("seq.gen.woggle", along(barSpan(kWoggleBar)));
            break;
        case Drag::Drift:
            setPercent("seq.gen.drift", along(barSpan(kDriftBar)));
            break;
        case Drag::Response:
            setPercent("seq.gen.response", along(wholeSpan(kResponseBar)));
            break;
        case Drag::Balance:
            setPercent("seq.gen.balance", along(barSpan(kBalanceBar)));
            break;
        case Drag::Roll:
            setRibbon(v, static_cast<int>(along(barSpan(kRollStrip))));
            break;
        case Drag::Row:
            if (const auto rows = noteRows(v); dragIndex_ < rows.count && rows.at(dragIndex_).drag)
                setPercent(rows.at(dragIndex_).key, along(wholeSpan(rows.rect(dragIndex_))));
            break;
        case Drag::Chance:
        {
            const ParamSource::ParamEdit edit{"seq.probability", percent((x - kChanceX) / kChanceW)};
            host_->values().setParams(host_->state().trackScope(dragIndex_), {&edit, 1}, dragGesture_);
            break;
        }
        default:
            break;
        }
    }

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDrag)
        {
            if (drag_ == Drag::None)
                return false;
            dragTo(x, y);
            return true;
        }
        if (e.value != touch::kUp && e.value != touch::kDown)
            return false;
        // The shell sends every release here, also of a touch that began on the knob strip.
        if (e.value == touch::kUp && ! touched_)
            return false;
        touched_ = e.value == touch::kDown;
        if (! latch_ && (gesture_ != 0 || ribbon_ != 0))
            stopGesture();
        drag_ = Drag::None;
        pressed_ = PressNone;
        unhear();
        if (! touched_)
            return true;
        letGo();
        focusAt(x, y);
        return press(x, y);
    }

    bool press(float x, float y)
    {
        const auto v = currentControls();
        const bool held = v.performance == 3;
        if (y < kWheelPanel.y - 4 && pressTopBar(v, x, y))
            return true;
        if (tab_ == Tracks)
            return pressTracks(v, x, y);
        if (contains(kBarTag, x, y))
        {
            pressed_ = PressBar;
            const int bars = base::barCount(v.patternLength);
            host_->state().bars.setCount(bars);
            if (bars > 1)
                host_->state().bars.select((shownBar() + 1) % bars);
            return true;
        }
        if (tab_ == Jam && contains(kPage, x, y))
            return pressJam(v, x, y);
        if (held) // the held bar replays its take: nothing else can change it
            return true;
        if (contains(kWheelPanel, x, y))
            return pressWheel(v, x, y);
        if (contains(kPage, x, y))
        {
            switch (tab_)
            {
            case Motion:
                pressMotion(v, x, y);
                break;
            case Beat:
                pressBeat(v, x, y);
                break;
            case Feel:
                pressFeel(v, x, y);
                break;
            case Kit:
                pressKit(v, x, y);
                break;
            case Notes:
                pressNotes(v, x, y);
                break;
            default:
                pressRhythm(v, x, y);
                break;
            }
            return true;
        }
        // Only steps in the played loop answer.
        for (int i = 0; i < base::kStepsPerBar; ++i)
            if (contains(stepCellRect(i), x, y))
            {
                const int step = shownBar() * base::kStepsPerBar + i;
                if (! v.editable(step))
                    return true;
                if (pinsSteps(v))
                    editGen(host_->state().selectedTrack, 2, (step - v.loopStart) % base::kStepsPerBar);
                else if (v.drums && v.drumNote < 0)
                    host_->showToast("Give it a note on KIT first");
                else if (v.drums)
                    host_->command({"seq.gen.drumStep", host_->state().selectedTrack - 1, step, v.drum});
                else
                    host_->command({"seq.toggleStep", host_->state().selectedTrack - 1, step, 0});
                return true;
            }
        return false;
    }

    bool pressTopBar(const GenerateControls& v, float x, float y)
    {
        if (contains(kActiveBtn, x, y))
        {
            if (v.performance != 3)
            {
                pressed_ = PressActive;
                toggleGenerator(v);
            }
            return true;
        }
        if (contains(kRhythmBadge, x, y))
        {
            explainRhythm();
            return true;
        }
        if (const int tab = segmentAt(kTabBar, kTabCount, x, y); tab >= 0)
        {
            openTab(static_cast<Tab>(tab));
            return true;
        }
        if (contains(kWriteBtn, x, y))
        {
            pressWrite(v);
            return true;
        }
        if (contains(kStepBtn, x, y))
        {
            host_->state().sequenceOnStep = true;
            host_->open("track.sequence");
            return true;
        }
        return false;
    }

    void toggleGenerator(const GenerateControls& v)
    {
        if (v.clip) // the track's notes do not play until then
            host_->showToast("Unfreeze to edit the notes");
        else
            setParam("seq.gen.on", v.enabled ? 0.0f : 1.0f);
    }

    bool pressWheel(const GenerateControls& v, float x, float y)
    {
        if (notHeard(v) && contains(kRouteSeg, x, y))
        {
            host_->command({"seq.gen.playNotes", host_->state().selectedTrack - 1, 0, 0});
            return true;
        }
        if (const int route = segmentAt(kRouteSeg, 3, x, y); route >= 0)
        {
            setParam("seq.gen.route", static_cast<float>(route));
            return true;
        }
        // Only a touch that starts on the ring owns rotation. Keep its scale for the whole gesture.
        const float dx = x - kWheelCx, dy = y - kWheelCy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= kWheelHubR + 4.0f)
            toggleGenerator(v);
        else if (dist <= kWheelOuterR + 18.0f)
        {
            const int steps =
                v.effectiveLength > GenerateView::kMaxWheelSteps ? currentView().wheelSteps : v.effectiveLength;
            dragSteps_ = std::clamp(steps, 1, GenerateView::kMaxWheelSteps);
            beginDrag(Drag::Wheel, v, x, y);
        }
        return true;
    }

    void pressRhythm(const GenerateControls& v, float x, float y)
    {
        if (contains(kLibraryPage, x, y))
        {
            regions_ = ! regions_;
            return;
        }
        if (regions_)
        {
            for (int region = 0; region < static_cast<int>(params::genRegions().size()); ++region)
                if (contains(regionTile(region), x, y))
                    return showRegion(v, region);
        }
        else
        {
            const auto cells = params::genRegionCells(libraryPage(v));
            for (int place = 0; place < static_cast<int>(cells.size()); ++place)
                if (contains(rhythmTile(place), x, y))
                    return chooseCell(v, cells[static_cast<std::size_t>(place)]);
        }
        for (int part = 0; part < 4; ++part)
            if (contains(partRowRect(part), x, y))
            {
                setParam("seq.gen.part", static_cast<float>(part));
                return;
            }
        for (int i = v.fixedRhythm() ? 2 : 0; i < 3; ++i)
            for (int side = 0; side < 2; ++side)
                if (contains(adjustButton(i, side), x, y))
                {
                    if (const auto* spec = host_->values().spec(kAdjustKeys[i]))
                    {
                        const auto value = host_->values().get(kAdjustKeys[i], host_->state().trackScope());
                        const float next = spec->step(value, side == 0 ? -1 : 1, false);
                        if (next != value)
                            setParam(kAdjustKeys[i], next);
                    }
                    return;
                }
    }

    void pressMotion(const GenerateControls& v, float x, float y)
    {
        const int track = host_->state().selectedTrack;
        if (const int mode = segmentAt(kModeSeg, 3, x, y); mode >= 0)
        {
            if (mode != (v.fixed ? 0 : v.groove ? 1 : 2))
                editGen(track, 1, mode);
        }
        else if (contains(kClearMotion, x, y))
        {
            if (! v.hasWoggle())
                return;
            pressed_ = PressClear;
            if (host_->command({"seq.gen.clearMotion", track - 1, 0, 0}))
                host_->showToast("WOGGLE, DRIFT and FUNKY ROLL off");
        }
        else if (contains(kWoggleBar, x, y))
            beginDrag(Drag::Woggle, v, x, y);
        else if (contains(kDriftBar, x, y))
            beginDrag(Drag::Drift, v, x, y);
        else if (contains(kInputKey, x, y))
        {
            pressed_ = PressInput;
            setParam("seq.gen.input", v.input == 1 ? 0.0f : 1.0f);
        }
        else if (contains(kClockKey, x, y))
        {
            pressed_ = PressClock;
            setParam("seq.gen.clock", v.clock == 1 ? 0.0f : 1.0f);
        }
        else if (contains(seedButton(0), x, y) || contains(seedButton(1), x, y))
            setParam("seq.gen.seed",
                     static_cast<float>((v.seed + (contains(seedButton(1), x, y) ? 1 : kSeeds - 1)) % kSeeds));
        else
        {
            const bool patched[kJacks] = {v.toHits, v.toRotate, v.toVel};
            for (int i = 0; i < kJacks; ++i)
            {
                if (! contains(jackRect(i), x, y) || (i < 2 && v.groove) || (i == 0 && v.fixedRhythm()))
                    continue;
                if (x >= jackRect(i).x + kJackW)
                    beginDrag(Drag::Depth, v, x, y, i);
                else if (! v.groove)
                {
                    pressed_ = PressJack + i;
                    setParam(kJackKeys[i], patched[i] ? 0.0f : 1.0f);
                }
            }
        }
    }

    void pressBeat(const GenerateControls& v, float x, float y)
    {
        if (const int style = styleAt(x, y); style >= 0)
            setParam("seq.gen.style", static_cast<float>(style));
        else if (const int part = segmentAt(kPartSeg, 2, x, y); part >= 0)
            host_->state().generatePart = part == 1;
        else if (const int mine = segmentAt(kMineSeg, 2, x, y); mine >= 0)
            setParam("seq.gen.mine", static_cast<float>(mine));
        else if (v.style == kOriginal)
            host_->showToast("Pick a KIT STYLE first");
        else if (contains(kMorphBar, x, y))
            beginDrag(Drag::Morph, v, x, y);
        else if (const int deck = segmentAt(kDeckSeg, 2, x, y); deck >= 0)
            deck_ = deck;
        else if (const int travel = segmentAt(kTravelSeg, static_cast<int>(std::size(kTravelNames)), x, y); travel >= 0)
            setParam("seq.gen.travel", static_cast<float>(travel));
        else if (contains(kSeedKey, x, y))
        {
            // The first tap brings back the last seed, the next ones go on from it. With SHIFT they go back.
            constexpr int kKitSeeds = GenerateControls::kSeeds;
            auto& seed = host_->state().generateSeed;
            if (const int beat = deckBeat(v); beat >= kBeats)
                seed = (beat - kBeats + (host_->state().shift ? kKitSeeds - 1 : 1)) % kKitSeeds;
            setParam(deckKey(), static_cast<float>(kBeats + seed));
        }
        else
            for (int i = 0; i < kBeats; ++i)
                if (contains(beatTile(i), x, y))
                {
                    if (const int beat = deckBeat(v); beat >= kBeats)
                        host_->state().generateSeed = beat - kBeats;
                    setParam(deckKey(), static_cast<float>(i));
                }
    }

    void pressFeel(const GenerateControls& v, float x, float y)
    {
        if (contains(kPad, x, y))
            beginDrag(Drag::Pad, v, x, y);
        else if (const int groove = segmentAt(kGrooveSeg, static_cast<int>(std::size(kQuarterNames)), x, y);
                 groove >= 0)
            setParam("seq.gen.feel", static_cast<float>(groove * 25));
        else if (const int roll = segmentAt(kRollSeg, static_cast<int>(std::size(kQuarterNames)), x, y); roll >= 0)
            setParam("seq.gen.roll", static_cast<float>(roll * 25));
        else if (const int count = segmentAt(kCountSeg, static_cast<int>(std::size(kCountNames)), x, y); count >= 0)
            setParam("seq.gen.maxCount", static_cast<float>(count + 1));
        else if (contains(kClearPins, x, y) && (v.pins | v.rests) != 0)
        {
            pressed_ = PressPins;
            const ParamSource::ParamEdit edits[] = {{"seq.gen.pins", 0.0f}, {"seq.gen.rests", 0.0f}};
            host_->values().setParams(host_->state().trackScope(), edits, ParamSource::nextGesture());
        }
    }

    void pressKit(const GenerateControls& v, float x, float y)
    {
        if (v.drumsFit && contains(kDrumsKey, x, y))
            return setParam("seq.gen.drums", v.drums ? 0.0f : 1.0f);
        if (v.drums)
            return pressDrums(v, x, y);
        const int track = host_->state().selectedTrack;
        if (const auto* roles = params::find("seq.gen.kit"))
            for (int i = 0; i < static_cast<int>(roles->enumLabels.size()); ++i)
                if (contains(roleTile(i), x, y))
                {
                    setParam("seq.gen.kit", static_cast<float>(i));
                    return;
                }
        if (const int beat = segmentAt(kBeatSeg, 2, x, y); beat >= 0)
        {
            if (v.kit == 0 && beat == 0)
                host_->showToast("Pick a role first");
            else if (v.kit != 0)
                setParam("seq.gen.kitCell", static_cast<float>(beat));
        }
        else if (contains(linkKey(v), x, y) || (contains(unlinkKey(v), x, y) && v.linked != 0))
            host_->command({"seq.gen.linkKit", track - 1, contains(linkKey(v), x, y) ? 1 : 0, 0});
        else if (v.melodic())
        {
            if (contains(around(listenTile(0), kResponseBar), x, y))
                host_->showToast("It follows the whole kit");
        }
        else if (const int relation = segmentAt(kRelationSeg, static_cast<int>(std::size(kRelations)), x, y);
                 relation >= 0)
        {
            if (relation != 0 && (v.listen == 0 || trackFlag(*host_, "seq.gen.on", v.listen)))
                host_->showToast("Choose a track playing steps");
            else
                follow(v, v.listen, relation);
        }
        else if (contains(kResponseBar, x, y))
            beginDrag(Drag::Response, v, x, y);
        else
            for (int i = 0; i < base::kTracks; ++i)
                if (contains(listenTile(i), x, y) && i + 1 != track)
                {
                    if (v.listen == i + 1)
                        follow(v, 0, 0);
                    else if (trackFlag(*host_, "seq.gen.on", i + 1))
                        host_->showToast("Choose a track playing steps");
                    else
                        follow(v, i + 1, v.relation != 0 ? v.relation : kAnswer);
                }
    }

    // NOTES' choice: 0 none, 1 BASS, 2 LEAD, 3 CHORDS, 4 TECHNO.
    static int voiceOf(const GenerateControls& v) noexcept
    {
        return v.melodic() ? v.kit - GenerateControls::kBass + 1 : 0;
    }
    void pickVoice(const GenerateControls& v, int voice)
    {
        if (voice != voiceOf(v))
            setParam("seq.gen.kit", static_cast<float>(voice == 0 ? 0 : GenerateControls::kBass + voice - 1));
    }
    // A tap on a stepper's key. The lists that have no end go round.
    void stepValue(std::string_view key, int way, bool round = false)
    {
        const auto* spec = params::find(key);
        if (spec == nullptr)
            return;
        const int low = static_cast<int>(spec->minValue), high = static_cast<int>(spec->maxValue);
        const int now = ownValue(key);
        int next = now + way;
        if (next < low || next > high)
            next = ! round ? now : next < low ? high : low;
        if (next != now)
            setParam(key, static_cast<float>(next));
    }
    int ownValue(std::string_view key) const
    {
        const auto* spec = params::find(key);
        const auto rest = spec != nullptr ? static_cast<float>(spec->defaultValue) : 0.0f;
        const float value = host_ == nullptr ? rest : trackParam(*host_, key, host_->state().selectedTrack, rest);
        return static_cast<int>(std::lround(value));
    }
    static bool goesRound(std::string_view key) noexcept
    {
        return key == "seq.gen.line" || key == "seq.gen.key" || key == "seq.gen.sampleKey";
    }
    bool pressStepper(RectF r, std::string_view key, float x, float y)
    {
        for (int side = 0; side < 2; ++side)
            if (contains(stepKey(r, side), x, y))
                stepValue(key, side == 0 ? -1 : 1, goesRound(key));
        return contains(r, x, y);
    }

    void pressNotes(const GenerateControls& v, float x, float y)
    {
        if (! v.melodic())
        {
            for (int i = 0; i < kVoices; ++i)
                if (contains(voiceTile(i), x, y))
                    pickVoice(v, i + 1);
            return;
        }
        if (const int voice = segmentAt(kVoiceSeg, kVoices + 1, x, y); voice >= 0)
            return pickVoice(v, voice);
        if (pressStepper(kKeyStep, "seq.gen.key", x, y) || pressStepper(kScaleStep, "seq.gen.scale", x, y))
            return;
        for (int bar = 0; bar < kPhraseBars; ++bar)
            if (contains(chordTile(bar), x, y))
                chordBar_ = bar;
        if (const auto* spec = params::find(kChordKeys[0]))
            if (const int degree = segmentAt(kDegreeSeg, static_cast<int>(spec->enumLabels.size()), x, y); degree >= 0)
                return setParam(kChordKeys[chordBar_], static_cast<float>(degree));
        const auto rows = noteRows(v);
        for (int i = 0; i < rows.count; ++i)
            if (const auto& row = rows.at(i); contains(rows.rect(i), x, y))
            {
                if (! row.live)
                    host_->showToast("It plays one note at a time");
                else if (row.drag)
                    beginDrag(Drag::Row, v, x, y, i);
                else
                    pressStepper(rows.rect(i), row.key, x, y);
            }
    }

    void pressDrums(const GenerateControls& v, float x, float y)
    {
        for (int d = 0; d < kDrums; ++d)
            if (contains(drumTile(d), x, y))
            {
                selectDrum(d);
                return hear(currentControls().drumNote);
            }
        if (contains(kDrumOnKey, x, y))
        {
            if (v.drumNote < 0)
                host_->showToast("Give it a note first");
            else
                setParam("seq.gen.drumsOff", static_cast<float>(v.drumsOff ^ 1 << v.drum));
        }
        else if (contains(drumNoteKey(0), x, y) || contains(drumNoteKey(1), x, y))
            hear(turnNote(v, contains(drumNoteKey(1), x, y) ? 1 : -1));
        else if (contains(kDrumAuto, x, y))
        {
            if (const auto* spec = params::find(kDrumNoteKeys[v.drum]))
                setParam(kDrumNoteKeys[v.drum], static_cast<float>(spec->maxValue));
            hear(currentControls().drumNote);
        }
        else if (const int beat = segmentAt(kPercSeg, 2, x, y); beat >= 0)
        {
            selectDrum(GenerateControls::kPerc);
            setParam("seq.gen.kitCell", static_cast<float>(beat));
        }
    }

    // The lead track and the relation to it, as one edit. A new lead starts on ANSWER, so the pick is heard at once,
    // and FIXED gives way to REACT, because FIXED ignores the kit.
    void follow(const GenerateControls& v, int listen, int relation)
    {
        const ParamSource::ParamEdit edits[] = {{"seq.gen.listen", static_cast<float>(listen)},
                                                {"seq.gen.relation", static_cast<float>(relation)},
                                                {"seq.gen.fixed", 0.0f}};
        const std::size_t count = relation != 0 && v.fixed ? 3 : 2;
        host_->values().setParams(host_->state().trackScope(), {edits, count}, ParamSource::nextGesture());
    }

    bool pressTracks(const GenerateControls& v, float x, float y)
    {
        if (const int bank = segmentAt(kBankSeg, 2, x, y); bank >= 0)
        {
            bank_ = bank;
            return true;
        }
        for (int r = 0; r < kBankRows; ++r)
        {
            if (! contains(kitRow(r), x, y))
                continue;
            const int t = bank_ * kBankRows + r + 1;
            if (x < 96)
                setTrackParam(*host_, "track.mute", t, trackFlag(*host_, "track.mute", t) ? 0.0f : 1.0f);
            else if (x < kTrackStepX)
                host_->selectTrack(t);
            else if (v.performance == 3)
                return true;
            else if (x >= kChanceX)
                beginDrag(Drag::Chance, v, x, y, t);
            else
            {
                const int step = static_cast<int>((x - kTrackStepX) / kTrackStepW);
                if (step >= base::kStepsPerBar)
                    return true;
                const auto* kit = host_->viewAs<GenerateKitView>("generate.kit");
                if (kit != nullptr && kit->drums[static_cast<std::size_t>(t - 1)])
                    host_->showToast("Its drums are on KIT");
                else if (kit != nullptr
                             ? kit->enabled[static_cast<std::size_t>(t - 1)] // a row marked STEP edits its steps
                             : trackFlag(*host_, "seq.gen.on", t))
                    editGen(t, 2, step);
                else
                    host_->command({"seq.toggleStep", t - 1, step, 0});
            }
        }
        return true;
    }

    bool pressJam(const GenerateControls& v, float x, float y)
    {
        const int track = host_->state().selectedTrack;
        if (contains(kCatchKey, x, y))
        {
            stopGesture();
            sendLive(3, 0);
            return true;
        }
        if (v.performance == 3)
            return true;
        if (contains(kFillKey, x, y))
            sendLive(2, 0);
        else if (const int hold = segmentAt(kHoldSeg, 2, x, y); hold >= 0)
        {
            stopGesture();
            latch_ = hold == 1;
        }
        else if (contains(kRollStrip, x, y))
            beginDrag(Drag::Roll, v, x, y);
        else if (contains(kBalanceBar, x, y))
            beginDrag(Drag::Balance, v, x, y);
        else
        {
            for (int i = 0; i < static_cast<int>(std::size(kJamNames)); ++i)
                if (contains(jamKey(i), x, y))
                {
                    const int next = gesture(v) == i + 1 && latch_ ? 0 : i + 1;
                    if (sendLive(0, next))
                    {
                        forgetEnded(v);
                        gesture_ = next;
                    }
                    return true;
                }
            for (int bar = 0; bar < kPhraseBars; ++bar)
                for (int shape = 0; shape < kPhraseBars; ++shape)
                    if (contains(shapeTile(bar, shape), x, y))
                        editGen(track, 3, (v.phrase & ~(3 << (2 * bar))) | (shape << (2 * bar)));
        }
        return true;
    }

    // --- live gestures
    // ------------------------------------------------------------------------------------------------
    bool sendLive(int action, int value) { return host_ && host_->command({"seq.gen.perform", action, value, 0}); }
    // STOP, another scene or another pattern ends the gestures in the engine by itself.
    int gesture(const GenerateControls& v) const noexcept { return ended_ == v.performancesEnded ? gesture_ : 0; }
    int ribbon(const GenerateControls& v) const noexcept { return ended_ == v.performancesEnded ? ribbon_ : 0; }
    void forgetEnded(const GenerateControls& v) noexcept
    {
        gesture_ = gesture(v);
        ribbon_ = ribbon(v);
        ended_ = v.performancesEnded;
    }
    void setRibbon(const GenerateControls& v, int amount)
    {
        if (amount == ribbon(v) || ! sendLive(1, amount))
            return;
        forgetEnded(v);
        ribbon_ = amount;
    }
    void stopGesture()
    {
        if (gesture_ && sendLive(0, 0))
            gesture_ = 0;
        if (ribbon_ && sendLive(1, 0))
            ribbon_ = 0;
    }
    void cancelInlineEdit() override
    {
        drag_ = Drag::None;
        grab_ = pushed_ = false;
        unhear();
        stopGesture();
    }
    bool mayLeave(std::string_view target) override
    {
        if (target.empty() && grabbed(currentControls())) // BACK lets go of the selector's value first
        {
            letGo();
            return false;
        }
        cancelInlineEdit();
        if (host_ && currentControls().performance == 3)
            sendLive(3, 0);
        return true;
    }
    void editGen(int track, int action, int value) { host_->command({"seq.gen.edit", track - 1, action, value}); }

    ScreenHost* host_;
    Tab tab_;
    int focus_ = kStopTabs; // the selector's place in stops()
    Stop focusStop_{.act = Stop::Act::Tabs}; // ... and what was there (focusIn)
    bool grab_ = false;     // its value is in hand
    bool pushed_ = false;   // its key is down
    int pressed_ = PressNone;
    int page_ = 0, pageCell_ = -1, pageTrack_ = 0; // RHYTHM's page as the user turned it (libraryPage)
    bool regions_ = false;                         // the index of regions covers the page
    int bank_ = 0;                                 // TRACKS' eight rows
    int deck_ = 0;                                 // BEAT's tiles set BEAT (0) or MORPH TO (1)
    int chordBar_ = 0;                             // NOTES' chord that the row of degrees sets
    bool latch_ = false;                           // JAM's LATCH
    bool hearing_ = false;                         // a drum sounds under the finger
    int gesture_ = 0, ribbon_ = 0;                 // the running JAM gesture (1-based) and ROLL amount
    std::uint32_t ended_ = 0;                      // ... and the view's count when they were sent
    bool touched_ = false;                         // a finger that went down on this body is still there
    Drag drag_ = Drag::None;
    int dragIndex_ = 0, dragSteps_ = 1;
    std::uint16_t dragScope_ = 0;
    std::uint32_t dragPopup_ = 0;
    std::uint64_t dragProject_ = 0, dragGesture_ = 0;
    struct Direction
    {
        float x, y;
    };
    mutable std::array<Direction, GenerateView::kMaxWheelSteps> directions_{};
    mutable int wheelSize_ = 0;
    mutable int drawnBar_ = 0;
    mutable bool drawnPlaying_ = false;
};

std::unique_ptr<Widget> makeGenerateBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<GenerateBody>(a);
}
} // namespace

void registerGenerate(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("GenerateBody", &makeGenerateBody);
    screens.add(ScreenSpec{.id = "track.generate",
                           .title = "GENERATE",
                           .parent = "track.sequence",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "GenerateBody",
                           .strip = tabStrip(Rhythm, false, false, false)});
}
} // namespace gui::screens
