// TRACK MENU (07-ui-design/screens/track-menu.md; UI-220…225, UI-258/259, UID-650…666; v1 ui/screens/trackmenu).
// Template full, context bar TRACK TYPE + BYPASS. The TrackPanel: identity block (chip, type / stretch / loop badges,
// name — the HOME tile header; at its right end the small MUTE button toggling track.muteMode between SOUND = STOP
// SOUND and STEPS = STOP STEPS), four header action slots, module cards and a device chain on audio tracks, with connectors
// only between chain neighbours, the wide SEQUENCE card (a 2 lpx accent line under each step of the shown bar that holds
// recorded movement: a point of an ON MOTION RECORD lane, MotionView::recordedSteps; PROB and the track's trig
// PROBABILITY at its top left, on knob 6 while the card has the focus) and under it the AUTOMATION bar.
// The cards, SEQUENCE and AUTOMATION span x 32…1248, the width of the header's actions. The cards
// are 168 lpx tall (ModuleCard), 12 lpx above SEQUENCE. The device chain's devices are 118 × 116 lpx, on the cards'
// thumbnail line. Drag the grip to move a device. Tap to open it. SHIFT + tap or a tap in BYPASS mode toggles bypass.
// The rotary stops on each of the chain's places in turn (an accent outline and corner, the chain scrolled to show
// it): on a device the six knobs edit that device, as the rack page binds them (tab "DEVICE n · NAME", its SHIFT page
// where it has one; bypassed devices too); on the place to add one they stay the chain's. A push opens the device
// (adds one on an empty place; BYPASS mode toggles its bypass). Past the first or last place it goes on to AMP /
// MIXER. BACK from the rack returns to the device it opened. A held step hides the cursor (the knobs lock the step).
// SHIFT + turn goes from line to line: header, actions, cards with the chain, sequence.
// The place to add a device is an outline in border-strong (ModuleCard::emptyPlace), no fill, no dashes.
//   - First tap / rotary focus binds the strip to the focused item (UI-223, UID-155), the second tap or a push opens
//     it; BACK from a module page returns with the focus on that module (UI-009).
//   - Opened: focus on BROWSE (SAMPLE, UI-222), SAMPLING/EDIT (THRU), SELECT CH (EXTERNAL MIDI), SELECT PLUGIN (PLUGIN,
//     freesp16 PR #16: the PLUGIN card names the track's CLAP instrument, view plugin.select; SELECT PLUGIN opens the
//     list. The card opens the PLUGIN page or the list for an empty slot. It binds the encoders to
//     the plug-in's parameters, gui/screens/plugin/PluginKnobs.h. PRESETS, left of SELECT
//     PLUGIN, opens the plug-in's presets, gui/screens/plugin/PluginPresets.h).
//   - THRU's SOURCE names the side (INT / USB tag), the device (LINE IN or the USB interface's name) and the channel;
//     knob 1 steps it, a tap or push opens THRU SOURCE (gui/popups/SourcePopup.cpp: device, then channel).
//   - DECK: PLAY / PAUSE, CUE (as long as it is held), SYNC and BROWSE; STOP under MUTE (deck.followStop: whether
//     DriftOS's STOP stops the song too); the page is the song's (DeckDisplay.h), running
//     through a playhead, beside the deck's own XY pad (DeckPadCard.h); the DEVICE CHAIN (three devices), MIXER and LFO
//     are a slim row under it, SEQUENCE a key under the pad. A finger that moves the song scratches, one on the whole song jumps; a tap on the song
//     binds its strip (DeckKnobs.h), a second one or a push opens the deck's page (DeckScreen.cpp). A tap on the pad's
//     name binds X, Y, DRY / WET and RELEASE, a second one opens DECK XY. A deck without a song opens BROWSE.
//   - While a step is held, cards whose strip holds a lock on that step get the mod corner badge (UID-658).
//   - BYPASS mode (UI-221, UiState::bypassMode): bypassable cards show the warn outline and a tap or push
//     toggles their bypass (the PLUGIN card: plugin.bypass); with BYPASS off a bypassed card focuses but does not open
//     (the manual, p.36).
//   - Track name (freesp16): the identity block's name row (the track's own name, else the sample's; with a name of
//     its own, the sample's name follows in text-3) ends in a pencil. A tap on the row, or the rotary on it (after the
//     MUTE MODE button) and a push, opens the TRACK NAME dialog (≤ 16 characters, empty = the sample's name again;
//     the view track.name, one undo step). Every track type has the row.
//   - MIDI FX (EXTERNAL MIDI and PLUGIN tracks, the view midiFx.slots): the SEQUENCE card leaves room for three tiles
//     MIDI FX1–FX3 (the slot's effect and its values in short; BYPASS; OFF while the current pattern plays the steps
//     dry). The first tap binds the strip to the slot's values (gui/screens/midifx/MidiFxKnobs.h), the second opens the
//     MIDI FX page on that slot (midiFx.select, track.midiFx); BYPASS mode: a tap toggles the slot's bypass.
// v2: the FX slots, the sample overview and the recorded motion come through views (fx.slots, samples, motion), FX
// bypass through the fx.toggleBypass command; the popups (track.type, the MIDI pickers) are opened by id.
#include "gui/screens/effects/FxView.h"
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/midifx/MidiFxKnobs.h"
#include "gui/screens/midifx/MidiFxView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/trackmenu/DeckDisplay.h"
#include "gui/screens/trackmenu/DeckKnobs.h"
#include "gui/screens/trackmenu/DeckPadCard.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/trackmenu/FxIconMotion.h"
#include "gui/screens/trackmenu/TrackNameView.h"

#include "gui/popups/InputSourcesView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/screens/plugin/PluginFreezeView.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/screens/plugin/PluginRouting.h"
#include "gui/screens/plugin/PluginView.h"

#include "gui/core/FastScroll.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/ampenvelope/AmpStrip.h"
#include "gui/screens/miditrack/ChordView.h"
#include "gui/screens/miditrack/MidiCcStrip.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/screens/mixer/MidiMix.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/LoadingWave.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include "params/Display.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace env = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;
using Thumb = ModuleCardModel::Thumb;
constexpr int kCardSlots = base::kKnobs + 1; // the places across the row
// The cards of a chain: one per place, and one more for the EXTERNAL MIDI row, whose CC1–CC4 share a place (2 × 2).
constexpr int kCards = kCardSlots + 1;
constexpr float kMixerFloorDb = -60.0f;

constexpr float kActionX[] = {584, 752, 920, 1088};
constexpr RectF kSequenceRow{32, 448, 1216, 88}, kMotion{32, 544, 1216, 64};
constexpr RectF kPluginMotion {32, 544, 608, 64}, kThruRect {648, 544, 192, 64},
                kCaptureRect {848, 544, 192, 64}, kModeRect {1048, 544, 200, 64};
constexpr RectF kPartMotion {32, 544, 880, 64}, kNotesToRect {920, 544, 160, 64}, kPartChRect {1088, 544, 160, 64};
constexpr RectF kSequence{32, 448, 1016, 88}, kGenerate{1056, 448, 192, 88};
// With MIDI FX: SEQUENCE and GENERATE on the left, the three MIDI FX tiles on their right (8 lpx apart).
constexpr RectF kSequenceMidiFx{32, 448, 436, 88}, kGenerateMidiFx{476, 448, 160, 88};
constexpr int kMidiFxSlots = params::midifx::kSlots;
// Controls are derived from the same rectangles for touch, focus and drawing.
constexpr RectF kExternalSequence {32, 448, 480, 88}, kExternalGenerate {520, 448, 192, 88};
constexpr RectF kSynthPreset {156, 168, 284, 32};
// Four devices fit the card (8 lpx inside its edges; three on the EXTERNAL MIDI row, midiCardRect). Only the top-left grip starts a reorder.
constexpr float kChipWidth = 118, kChipHeight = ModuleCard::kThumbH, kChipGap = 8, kChipPitch = kChipWidth + kChipGap;
constexpr float kChipGripWidth = 74, kChipGripHeight = 44;
// A finger on the SP-16's resistive panel wanders while it rests and as it lifts, and the unit reports every move of
// 2 px or more: on a unit, most taps moved up to 15 px and a few more than 20. A touch stays a tap on the device it went
// down on until it has moved kDragSlop; only then does it drag a device or scroll the chain.
constexpr float kDragSlop = touch::kTapSlop;
// A dragged device scrolls the chain toward an edge once it is this far from where it went down, in that direction.
constexpr float kRevealSlop = 10;
constexpr RectF kMuteMode {456, 170, 112, 28}; // the identity row's MUTE MODE button (≥ 44 lpx hit, kMuteModeHit)
constexpr RectF kFreeze{288, 162, 148, 42};
constexpr RectF kMuteModeHit {448, 160, 128, 48};
// The name row (freesp16): the item under the badges, the pencil at its right end; the focus ring is 4 lpx outside it,
// the hit area reaches down to the separator (the MUTE MODE button's hit area, checked first, keeps its overlap).
constexpr RectF kNameRow {28, 208, 544, 32}, kNameHit {24, 206, 552, 48};
// EXTERNAL MIDI: AUDIO IN (track.synthInput), and DECK: STOP (deck.followStop), under MUTE MODE at the name row's right
// end; the row ends before it.
constexpr RectF kLowChip {456, 210, 112, 28}, kLowChipHit {448, 208, 128, 44};
constexpr RectF kNameRowShort {28, 208, 412, 32}, kNameHitShort {24, 206, 420, 48};
constexpr RectF actionRect(int slot) noexcept
{
    return {kActionX[slot], 168, 160, 72};
}

// --- strips bound on focus (track-menu.md "Knob strip") ---
constexpr StripSpec kPlaybackStrip {"PLAYBACK",
                                    {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                     "playback.loop", "track.triggerMode"}};
// The SEQUENCE card puts the track's trig PROBABILITY (seq.probability) on knob 6, where users' notes on the custom
// stock firmware place trig chance (its 6th encoder). With a step held knob 6 is that step's chance on every card
// (from mtslp's openSP): 0–100 %, then the pass conditions (1ST, !1ST, 1:2 … 8:8). SHIFT keeps the card's own knob 6.
constexpr StripSpec kLfoStrip {"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "", "", ""}},
    kSeqStrip {"SEQUENCE", {"", "", "", "", "", "seq.probability"}},
    kGenerateStrip {"GENERATE",
                    {"seq.gen.on", "seq.gen.style", "seq.gen.feel", "seq.gen.roll", "seq.gen.woggle", "seq.gen.route"}},
    kChainStrip {"DEVICE CHAIN", {}}, kMixerStrip {"MIXER", {"track.volume", "track.pan", "send.amount"}};
constexpr StripSpec kNoteStrip {"NOTE", {"chords.lock", "chords.set", "chords.transpose", "chords.invert",
                                         "chords.voices", "chords.strum"}};
constexpr std::array<ColumnSpec, base::kKnobs> kChordColumns {{
    {"Chord Lock", ColumnSpec::Kind::Bool}, {"Chord Set", ColumnSpec::Kind::Enum},
    {"Transpose", ColumnSpec::Kind::Integer, -24, 24}, {"Invert", ColumnSpec::Kind::Integer, -7, 7},
    {"Voices", ColumnSpec::Kind::Integer, 0, 8}, {"Strum", ColumnSpec::Kind::Integer, -40, 40},
}};
constexpr StripSpec kBrowseStrip {"BROWSE", {}}, kLiveStrip {"LIVE SAMPLING", {}}, kEditStrip {"SAMPLING/EDIT", {}},
    kSelectChStrip {"SELECT CH", {}}, kAs1BankStrip {"BANK SELECT", {}}, kAs1ProgStrip {"PROG CHANGE", {}},
    // BANK SELECT / PROG CHANGE of every other synth preset (midi.*)
    kBankStrip {"BANK SELECT", {"midi.bankMsb", "midi.bankLsb", "", "", "", ""}},
    kProgStrip {"PROG CHANGE", {"midi.program", "", "", "", "", ""}},
    kScaleStrip {"SET SCALE", {"midi.scale.area", "", "midi.scale.root", "", "", ""}},
    // v1's mixer.softLimiter was the project's bSoftLimitter: v2's project.softLimiter.
    kLimiterStrip {"SOFT LIMITER", {"project.softLimiter", "", "", "", "", ""}},
    kMotionRecStrip {"MOTION RECORD", {"track.motionRec", "", "", "", "", ""}}, kMotionStrip {"AUTOMATION", {}},
    // The plug-in's encoders' page (PluginKnobs::strip, bound in its place).
    kPluginStrip {"PLUGIN", {}}, kSelectPluginStrip {"SELECT PLUGIN", {}}, kPresetsStrip {"PRESETS", {}},
    kMuteModeStrip {"MUTE MODE", {"track.muteMode", "", "", "", "", ""}}, kNameStrip {"TRACK NAME", {}},
    kDeckStopStrip {"STOP BUTTON", {kDeckFollowStopKey, "", "", "", "", ""}},
    // EXTERNAL MIDI's AUDIO IN: OFF, IN 1-2 (stereo), IN 1 or IN 2 (mono) played through the track, and that audio's
    // level, pan, send and output (while it is OFF the MIXER screen has the MIDI MIXER, CC7 / CC10 / CC91, instead).
    kAudioInStrip {"AUDIO IN", {"track.synthInput", "track.volume", "track.pan", "send.amount", "track.output", ""}},
    // THRU SOURCE: LINE IN (stereo, L, R, L+R) or a USB interface's pair / channel.
    kSourceStrip {"SOURCE", {"track.input", "", "", "", "", ""}},
    kDeckStrip = DeckKnobs::kStrip, kDeckPadStrip = DeckPadCard::kStrip;

// --- the six slots and four header actions per track type (track-menu.md "The six slots per track type") ---
struct Card
{
    std::string_view id, title;
    Thumb thumb;
    std::string_view opens;
    const StripSpec* strip;
    bool disabled = false;
    int port = 0;
};
struct Action
{
    enum class Kind : std::uint8_t
    {
        None,
        Button,
        Value,
        Toggle
    } kind = Kind::None;
    std::string_view label {}, opens {}, value {};
    const StripSpec* strip = nullptr;
    std::string_view binds {};
    UiCommand runs {}; // a Button that opens nothing
};
struct Chain
{
    std::array<Card, kCards> cards;
    std::uint8_t links; // bit n = connector after slot n
    bool sequence;
    std::array<Action, 4> actions;
    int openFocus; // item focused when the screen opens: action slot
};
using AK = Action::Kind;
constexpr Card kNoCard {};
constexpr Card kPlayback {"playback", "PLAYBACK", Thumb::Wave, "track.playback", &kPlaybackStrip};
constexpr Card kAmp {"ampEnvelope", "AMP ENVELOPE", Thumb::Envelope, "track.ampEnvelope", &amp::kStrip};
constexpr Card kDeviceRack {"deviceRack", "DEVICE CHAIN", Thumb::None, "track.rack", &kChainStrip};
constexpr Card kMixer {"mixer", "MIXER", Thumb::Mixer, "mixer", &kMixerStrip};
constexpr Card kMidiMixer {"mixer", "MIDI MIXER", Thumb::Mixer, "mixer", &kMidiMixStrip};
constexpr Card kLfo {"lfo", "LFO", Thumb::Lfo, "track.lfo", &kLfoStrip};
constexpr Card kNote {"note", "NOTE", Thumb::Keys, "track.note", &kNoteStrip};
constexpr Card kCc1 {"cc1", "CC1", Thumb::Port, "track.cc1", &MidiCcStrip::page(1), false, 1};
constexpr Card kCc2 {"cc2", "CC2", Thumb::Port, "track.cc2", &MidiCcStrip::page(2), false, 2};
constexpr Card kCc3 {"cc3", "CC3", Thumb::Port, "track.cc3", &MidiCcStrip::page(3), false, 3};
constexpr Card kCc4 {"cc4", "CC4", Thumb::Port, "track.cc4", &MidiCcStrip::page(4), false, 4};
constexpr Card kPlugin {"plugin", "PLUGIN : NONE", Thumb::Instrument, "track.plugin", &kPluginStrip};

// The MIXER / MIDI MIXER card is narrower than a place. The card after it, LFO on every
// row, starts that much earlier and is that much wider.
constexpr float kMixerW = 112, kMixerFreed = 160 - kMixerW;
constexpr float kMidiMixerW = kNotesToRect.w; // shares its column with the pad on External MIDI tracks

// An EXTERNAL MIDI track's cards: NOTE, CC1–CC4 (2 × 2 in one block), DEVICE CHAIN (three devices wide), MIDI MIXER,
// LFO. MIDI XY shares the mixer column. AUDIO IN replaces MIDI MIXER with the track's own MIXER.
constexpr std::array<Card, kCards> kMidiCards {kNote, kCc1, kCc2, kCc3, kCc4, kDeviceRack, kMidiMixer, kLfo};
constexpr std::array<Card, kCards> kMidiAudioCards {kNote, kCc1, kCc2, kCc3, kCc4, kDeviceRack, kMixer, kLfo};
constexpr int kMidiRackCard = 5;
// Eight-pixel gutters throughout. The sequence ends under CC2/4. The three-device rack
// spans Generate + FX1. Mixer, XY, LFO, FX2/3 and the route buttons follow the header columns.
constexpr float kMidiChainW = kPartMotion.x + kPartMotion.w - kExternalGenerate.x;
static_assert(kMidiChainW >= 2 * ModuleCard::kInset + 2 * kChipPitch + kChipWidth);
inline RectF midiCardRect(int card) noexcept
{
    constexpr float gap = 8;
    const auto note = ModuleCard::rect(0, true);
    const float ccX = note.right() + gap, ccW = kExternalSequence.right() - ccX;
    switch (card)
    {
    case 0:
        return note;
    case kMidiRackCard:
        return {kExternalGenerate.x, note.y, kMidiChainW, note.h};
    case 6:
        return {kNotesToRect.x, note.y, kMidiMixerW, 80};
    case 7:
        return {kPartChRect.x, note.y, kPartChRect.w, note.h};
    default:
    {
        const int k = card - 1;
        constexpr float h = 80;
        const float w = (ccW - 8) / 2;
        return {ccX + static_cast<float>(k % 2) * (w + 8), note.y + static_cast<float>(k / 2) * (note.h - h), w, h};
    }
    }
}

// The lower half of the EXTERNAL MIDI mixer column opens the controller pad.
constexpr RectF kMidiXy {kNotesToRect.x, ModuleCard::kY + 88, kMidiMixerW, 80};

// A DECK track's cards, a slim row under the song: DEVICE CHAIN with its title beside the devices, all three
// at once, MIXER and LFO.
constexpr float kDeckRowY = 544, kDeckRowH = 64, kDeckGap = 12, kDeckLfoW = 160;
constexpr float kDeckChainText = 148; // the devices start so far into the chain
constexpr RectF kDeckLfo {DeckDisplay::kArea.x + DeckDisplay::kArea.w - kDeckLfoW, kDeckRowY, kDeckLfoW, kDeckRowH};
constexpr RectF kDeckMixer {kDeckLfo.x - kDeckGap - kMixerW, kDeckRowY, kMixerW, kDeckRowH};
constexpr RectF kDeckChain {32, kDeckRowY, kDeckMixer.x - kDeckGap - 32, kDeckRowH};
static_assert(kDeckChain.w - kDeckChainText - ModuleCard::kInset >= kChipPitch * kDeckDevices - kChipGap);
constexpr RectF kDeckPad {908, DeckDisplay::kArea.y, 340, DeckDisplay::kArea.h};
constexpr RectF kDeckSequence {kDeckPad.x, kDeckRowY, kDeckPad.w, kDeckRowH}; // a key: a tap opens it

// The rotary visits the available header controls, actions, cards and sequence controls in screen order.
constexpr int kCard0 = 4, kSeqItem = kCard0 + kCards, kMotionItem = kSeqItem + 1, kMuteItem = kMotionItem + 1,
              kNameItem = kMuteItem + 1, kSynthItem = kNameItem + 1, kFreezeItem = kSynthItem + 1,
              kAudioInItem = kFreezeItem + 1, kGenerateItem = kAudioInItem + 1, kDeckItem = kGenerateItem + 1,
              kDeckPadItem = kDeckItem + 1, kDeckStopItem = kDeckPadItem + 1, kMidiXyItem = kDeckStopItem + 1,
              kThruItem = kMidiXyItem + 1, kCaptureItem = kThruItem + 1, kModeItem = kCaptureItem + 1,
              kNotesToItem = kModeItem + 1, kPartChItem = kNotesToItem + 1, kMidiFx0 = kPartChItem + 1,
              kLastItem = kMidiFx0 + kMidiFxSlots - 1;
constexpr int kFocusOrder[] = {
    kFreezeItem, kMuteItem, kNameItem, kAudioInItem, kDeckStopItem, kSynthItem, 0, 1, 2, 3,
    kDeckItem, kDeckPadItem, // over the cards
    4, 5, 6, 7, 8, 9, 10, kMidiXyItem, 11, kSeqItem, kGenerateItem, kMidiFx0, kMidiFx0 + 1, kMidiFx0 + 2, kMotionItem,
    kThruItem, kCaptureItem, kModeItem, kNotesToItem, kPartChItem};
constexpr int kActionsAt = 6; // the header controls before the actions in kFocusOrder
static_assert(kFocusOrder[kActionsAt] == 0);

// By v1's track mode (TrackInfo trackMode: Sample 0, External MIDI 1, Thru 2, Plugin 4, Deck 5). An EXTERNAL MIDI track has
// four: with the TORAIZ AS-1's header (its bank and program names) or not, and with AUDIO IN playing or not.
constexpr int kModes = 6, kAs1Chain = 3, kAs1AudioChain = kModes, kMidiAudioChain = kModes + 1;
constexpr Chain kChains[kModes + 2] = {
    // Sample
    {{kPlayback, kAmp, kDeviceRack, kNoCard, kNoCard, kMixer, kLfo, kNoCard},
     0b10011,
     true,
     {Action {AK::Toggle, "MOTION RECORD", {}, {}, &kMotionRecStrip, "track.motionRec"},
      Action {AK::Button, "LIVE SAMPLING", "sampling.live", {}, &kLiveStrip},
      Action {AK::Button, "BROWSE", "track.browse", {}, &kBrowseStrip},
      Action {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip}},
     2},
    // External MIDI. CC1–CC4 are 2 × 2 tiles beside a three-device DEVICE CHAIN: it holds the inserts AUDIO IN plays
    // through (midiCardRect).
    {kMidiCards,
     0,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "midi.bankSelect", "M000 L000", &kBankStrip},
      Action {AK::Value, "PROG CHANGE", "midi.progChange", "000", &kProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
    // Thru
    {{kNoCard, kNoCard, kDeviceRack, kNoCard, kNoCard, kMixer, kLfo, kNoCard},
     0b10000,
     false,
     {Action {AK::Value, "SOURCE", popups::kSourcePopup, "LINE IN", &kSourceStrip, "track.input"}, Action {},
      Action {AK::Toggle, "SOFT LIMITER", {}, {}, &kLimiterStrip, "project.softLimiter"},
      Action {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip}},
     3},
    // External MIDI on the TORAIZ AS-1 preset (MID-060)
    {kMidiCards,
     0,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "as1.bankSelect", "U1", &kAs1BankStrip},
      Action {AK::Value, "PROG CHANGE", "as1.progChange", "P01", &kAs1ProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
    // NOTE comes first, then the instrument, its device chain and mixer.
    {{kNote, kPlugin, kDeviceRack, kNoCard, kNoCard, kMixer, kLfo, kNoCard},
     0b10011,
     true,
     {Action {AK::Toggle, "MOTION RECORD", {}, {}, &kMotionRecStrip, "track.motionRec"},
      Action {AK::Button, "PRESETS", "plugin.presets", {}, &kPresetsStrip},
      Action {AK::Button, "SELECT PLUGIN", "plugin.select", {}, &kSelectPluginStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     2},
    // Deck: the song is above the cards (kDeckChain …).
    {{kNoCard, kNoCard, kDeviceRack, kNoCard, kNoCard, kMixer, kLfo, kNoCard},
     0,
     false,
     {Action {AK::Button, "PLAY", {}, {}, &kDeckStrip, {}, {kDeckPlay}},
      Action {AK::Button, "CUE", {}, {}, &kDeckStrip, {}, {kDeckCue, 1}},
      Action {AK::Button, "SYNC", {}, {}, &kDeckStrip, {}, {kDeckSyncKey, 1}},
      Action {AK::Button, "BROWSE", "track.browse", {}, &kDeckStrip}},
     0},
    // External MIDI on the AS-1 preset while AUDIO IN plays: the regular MIXER in MIDI MIXER's place.
    {kMidiAudioCards,
     0,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "as1.bankSelect", "U1", &kAs1BankStrip},
      Action {AK::Value, "PROG CHANGE", "as1.progChange", "P01", &kAs1ProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
    // External MIDI while AUDIO IN plays.
    {kMidiAudioCards,
     0,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "midi.bankSelect", "M000 L000", &kBankStrip},
      Action {AK::Value, "PROG CHANGE", "midi.progChange", "000", &kProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
};
constexpr std::string_view kTypeBadges[kModes] = {"SMPL", "MIDI", "THRU", "", "PLUG", "DECK"};
constexpr int modeIndex(int mode) noexcept
{
    return mode >= 0 && mode < kModes ? mode : 0;
}

// The TORAIZ AS-1's preset names (v1 core/util/midi/As1Program.h, UNVERIFIED there): banks U1–U5, F1–F5 at MSB 0,
// LSB 0–9; programs P01–P99 = Program Change 0–98.
constexpr std::string_view kAs1Banks[] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
constexpr int kAs1Programs = 99;



class TrackPanel final : public Widget, public StripOwner, public HoldOwner, public LeaveGuard
{
public:
    explicit TrackPanel(const BodyArgs& a) noexcept
        : host_(a.host), knobs_(a.host), midiFxKnobs_(a.host), ccStrip_(a.host), deckKnobs_(a.host), deckDisplay_(a.host),
          deckPad_(a.host, kDeckPad)
    {
        if (host_ != nullptr)
        {
            mode_ = trackMode(*host_, host_->state().selectedTrack);
            as1_ = usesAs1(*host_);
            audio_ = mode_ == kExternalMidi && audioIn(host_->state().selectedTrack) != 0;
            focus_ = returnFocus();
            settleFocus();
            if (rackFocused()) // BACK from the rack: the selector resumes on the device it opened
                rackCursor_ = rackPosition(state().rackSlot);
            s_returnFocus = -1;
            s_returnCard = {};
            boundFocus_ = -2;
        }
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        auto& h = *host_;
        const auto& p = ctx.palette;
        const int t = h.state().selectedTrack;
        const int mode = trackMode(h, t);
        const bool as1 = usesAs1(h);
        const bool audio = mode == kExternalMidi && audioIn(t) != 0; // AUDIO IN swaps MIDI MIXER for the regular MIXER
        if (mode != mode_ || as1 != as1_ || audio != audio_)
        {
            const bool modeChanged = mode != mode_;
            mode_ = mode;
            as1_ = as1;
            audio_ = audio;
            if (modeChanged)
                focus_ = chain().openFocus;
            boundFocus_ = -2;
        }
        settleFocus(); // a Freeze that lands while the focus is on what the print holds
        if (const auto* v = mode_ == kPluginMode ? h.viewAs<PluginPageView>("plugin.page") : nullptr)
            pluginChanges_ = v->changes; // drawn with these values (the strip too, whatever holds the focus)
        bindFocused();
        ccNames_ = focusedCcPage() > 0 ? h.viewAs<SynthCcNames>(kSynthCcNamesView) : nullptr;
        const auto colour = padInk(h, t);
        const float corner = p.noir ? 0 : (p.driftos ? tk::radiusL : (p.classic ? 2 : tk::radiusM));
        if (p.cloudPop)
        {
            dl.fill({16, 152, 1248, 472}, theme::withOpacity(p.surface1, 0.25f), 26);
            glassPanels(dl, p, t);
        }
        else
        {
            dl.fill({16, 152, 1248, 472}, p.classic ? p.bg : p.surface1, corner);
            dl.stroke({16, 152, 1248, 472}, colour, tk::borderTrackFrame, corner);
        }
        draw::hline(dl, 32, 1248, 256, p.cloudPop ? theme::withOpacity(p.border, 0.5f) : p.border);
        identity(dl, ctx, t, colour);
        const auto& c = chain();
        for (int s = 0; s < 4; ++s)
            action(dl, ctx, s, c.actions[static_cast<std::size_t>(s)], focus_ == s);
        const auto lockMask = lockedCards();
        drawnMixerLevel_ = mixerLevel();
        drawnMidi_ = h.feeds().midi(t);
        fxFrame(ctx.nowMs); // ANIMATED FX ICONS: this frame's poses of the FX cards' icons
        for (int s = 0; s < kCards; ++s)
            if (drawsCard(s))
                ModuleCard::draw(dl, ctx, card(s, colour, lockMask));
        for (int s = 0; s < kCardSlots - 1; ++s)
            if (c.links & (1u << s))
                ModuleCard::connector(dl, ctx, s, compactCards());
        if (hasRack())
            drawRack(dl, ctx, colour);
        if (mode_ == kDeckMode)
        {
            deckDisplay_.draw(dl, ctx, deck(), colour, focus_ == kDeckItem);
            deckPad_.draw(dl, ctx, deck(), focus_ == kDeckPadItem);
            Button::draw(dl, ctx, kDeckSequence, {.label = "SEQUENCE", .focused = focus_ == kSeqItem});
            return;
        }
        if (mode_ == kExternalMidi)
        {
            draw::panelFace(dl, p, kMidiXy, p.surface2, tk::radiusM, focus_ == kMidiXyItem);
            dl.text(kMidiXy.x + kMidiXy.w / 2, kMidiXy.y + 16, Align::Centre, TextStyleId::Label, p.text1, "MIDI XY");
            const auto pad = ModuleCard::thumb(kMidiXy);
            dl.fill(pad, p.surface1, tk::radiusS);
            const float x = pad.x + pad.w * 0.67f, y = pad.y + pad.h * 0.4f;
            dl.fill({x, pad.y, 1, pad.h}, colour);
            dl.fill({pad.x, y, pad.w, 1}, colour);
            dl.fill({x - 5, y - 5, 11, 11}, colour, 5);
            dl.fill({x - 2, y - 2, 5, 5}, p.surface1, 2);
        }
        sequence(dl, ctx, c.sequence);
        if (c.sequence)
            generate(dl, ctx, colour);
        if (const auto* v = midiFx())
        {
            drawnMidiFx_ = v->changes + 1;
            for (int s = 0; s < kMidiFxSlots; ++s)
                midiFxTileDraw(dl, ctx, *v, s);
        }
        if (mode_ == kPluginMode)
        {
            routeTile(dl, ctx, kThruItem, kThruRect, kThruKey, "NOTE THRU");
            routeTile(dl, ctx, kCaptureItem, kCaptureRect, kCaptureKey, "CAPTURE TO");
            drawnMode_ = captureMode(*host_);
            routeTile(dl, ctx, kModeItem, kModeRect, {}, "CAPTURE", kCaptureModes[static_cast<unsigned>(drawnMode_)]);
        }
        else if (mode_ == kExternalMidi)
        {
            const int part = static_cast<int>(host_->values().get(kNotesToKey, state().trackScope()));
            const int dest = base::partTrack(part);
            const bool missing = part && (!dest || trackMode(*host_, dest) != kPluginMode);
            const int ch = part ? base::partChannel(part) : static_cast<int>(host_->values().get("midi.out.channel", state().trackScope()));
            const auto name = missing ? std::string("MISSING") : part ? "TRACK " + std::to_string(dest) : std::string("MIDI OUT");
            routeTile(dl, ctx, kNotesToItem, kNotesToRect, {}, "NOTES TO", name);
            routeTile(dl, ctx, kPartChItem, kPartChRect, {}, part ? "PART CH" : "OUT CH", ch ? "CH " + std::to_string(ch) : "—");
        }
        motionBar(dl, ctx, c.sequence, colour);
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        if (mode_ == kPluginMode && captureMode(*host_) != drawnMode_)
            return true;
        if (fxDirty(nowMs))
            return true;
        const auto& st = host_->state();
        if (mode_ == kExternalMidi && (audioIn(st.selectedTrack) != 0) != audio_)
            return true; // AUDIO IN turned on or off: MIXER and MIDI MIXER swap
        const auto& feeds = host_->feeds();
        const auto& level = feeds.track(st.selectedTrack);
        const bool audioMeterMoving = ! midiMix() && level.levelNeedsRedraw(kMixerFloorDb);
        if (feeds.position(st.selectedTrack) >= 0 || st.selected().loading >= 0 || st.stepHeld > 0 ||
            audioMeterMoving || mixerLevel() != drawnMixerLevel_ || feeds.midi(st.selectedTrack) != drawnMidi_)
            return true;
        if (const auto* m = midiFx(); m != nullptr && m->changes + 1 != drawnMidiFx_)
            return true; // the MIDI FX tiles
        if (mode_ == kDeckMode && (deckDisplay_.dirty(deck(), nowMs) || deckPad_.dirty(deck(), nowMs)))
            return true;
        const auto* v = mode_ == kPluginMode ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
        return (mode_ == kPluginMode && (drawnFreeze_ != freezeState() ||
                                         (drawnFreeze_ == PluginFreezeState::Printing && freezeWave_.dirty(nowMs)))) ||
               (v != nullptr && v->changes != pluginChanges_); // the plug-in's values on the strip
    }

    // --- StripOwner: the focused card's encoders ---------------------------------------------------------------
    const StripSpec* heldStrip() const override
    {
        if (! chanceHeld())
            return nullptr;
        if (heldSource_ != boundStrip_) // the shell binds a new strip object
        {
            heldSource_ = boundStrip_;
            heldIndex_ ^= 1u;
        }
        auto& strip = heldStrips_[heldIndex_];
        strip = boundStrip_ != nullptr ? *boundStrip_ : kSeqStrip;
        strip.columns[kChanceColumn] = kProbability;
        return &strip;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (boundStrip_ == &kNoteStrip)
            for (std::size_t i = 0; i < kChordColumns.size(); ++i)
                if (key == kNoteStrip.columns[i])
                    return &kChordColumns[i];
        if (key == amp::kDestination)
            return &amp::kDestColumn;
        if (boundStrip_ == &kDeckStrip)
            return DeckKnobs::spec(key);
        return MidiFxKnobs::isKey(key) ? midiFxKnobs_.stripSpec(key) : knobs_.stripSpec(key);
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 == kChanceColumn && chanceHeld())
        {
            const int step = state().heldPatternStep();
            float lock = 0;
            c.locked = c.locked || host_->values().lockOf(kCondition, state().trackScope(), step, lock);
            chanceText(chanceOf(step), chanceText_);
            c.valueText = chanceText_.view();
            return;
        }
        if (boundStrip_ == &kNoteStrip && host_ != nullptr)
        {
            if (const auto* v = host_->viewAs<ChordView>("chords"))
            {
                c.stepped = true;
                c.valueText = v->menuValues[column0];
            }
            else
                c.disabled = true;
            return;
        }
        if (boundStrip_ == &amp::kStrip && host_ != nullptr)
            return amp::column(*host_, column0, c);
        if (boundStrip_ == &kDeckStrip)
            return deckKnobs_.column(column0, c);
        if (boundStrip_ == &kDeckPadStrip)
            return deckPad_.column(column0, c);
        if (midiFxKnobs_.stripColumn(c))
            return;
        if (const int page = focusedCcPage(); page > 0)
            ccStrip_.column(page, column0, c, ccNames_, true);
        else if (boundStrip_ == &kMidiMixStrip)
            midiMixReadout(*host_, column0, c, mixLabels_);
        else
            knobs_.stripColumn(column0, c);
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (column0 == kChanceColumn && chanceHeld())
        {
            turnChance(detents);
            return true;
        }
        if (boundStrip_ == &kNoteStrip && host_ != nullptr)
            return host_->command({"chords.edit", static_cast<int>(ChordAction::MenuTurn), column0, detents});
        if (boundStrip_ == &amp::kStrip && host_ != nullptr)
            return amp::turn(*host_, spec, detents);
        if (boundStrip_ == &kDeckStrip)
            return deckKnobs_.turn(column0, detents, fine);
        if (midiFxKnobs_.stripTurn(spec, detents, fine))
            return true;
        if (const int page = focusedCcPage(); page > 0)
            return ccStrip_.turn(page, column0, detents, fine);
        return PluginKnobs::isKey(boundKey(column0)) && knobs_.stripTurn(column0, detents, fine);
    }
    UiCommand stripTapCommand(int column0) const override
    {
        if (boundStrip_ == &kNoteStrip && (column0 == 0 || column0 == 1))
            return {"chords.edit", static_cast<int>(column0 == 0 ? ChordAction::MenuTurn : ChordAction::Bank)};
        return {};
    }
    bool stripReset(int column0, std::string_view key) override
    {
        if (PluginKnobs::isKey(key))
            return host_->command({"plugin.reset", column0, 0, state().shift ? 1 : 0});
        if (boundStrip_ == &kDeckStrip)
            return deckKnobs_.reset(key);
        return midiFxKnobs_.stripReset(key);
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (host_->state().shift)
                moveLine(e.value);
            else
                moveFocus(e.value);
            bindFocused();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Release && cueHeld_)
        {
            endCue();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            rackTouch_ = {}; // each touch starts afresh
            dropDeck();
        }
        const double ms = e.timeNs > 0 ? static_cast<double>(e.timeNs) / 1e6 : ctx.nowMs;
        if (mode_ == kDeckMode && touchDeck(e.value, x, y, ctx.nowMs, ms))
            return true;
        if (rackTouch_.active || (hasRack() && e.value == touch::kDown && contains(rackRect(), x, y)))
            return touchRack(e.value, x, y);
        if (e.value != touch::kDown)
            return false;
        for (int i = 0; i <= kLastItem; ++i)
            if (frozenHeld(i) && contains(itemRect(i), x, y))
            {
                host_->showToast(i == kSeqItem || isNoteCard(i) || i >= kGenerateItem
                                     ? "Unfreeze to edit the notes"
                                     : "Unfreeze to edit the instrument");
                return true;
            }
            else if (focusable(i) && contains(itemRect(i), x, y))
            {
                // GENERATE, the AUTOMATION bar and the name row (its dialog) open on the first tap.
                const bool card = i >= kCard0 && (i < kMidiXyItem || i >= kMidiFx0) &&
                                  i != kGenerateItem && i != kMotionItem &&
                                  i != kNameItem && i != kSynthItem && i != kFreezeItem &&
                                  ! (i == kSeqItem && mode_ == kDeckMode);
                if (toggleBypass(i, state().shift))
                    return true;         // BYPASS mode: the tap toggles the module's bypass (UI-221)
                if (card && focus_ != i) // first tap focuses and binds the strip (UI-223)
                {
                    focus_ = i;
                    bindFocused();
                }
                else
                    activate(i); // buttons act on the first tap, cards on the second (UID-155)
                return true;
            }
        return contains(bounds(), x, y);
    }
    void releaseHold() override // HoldOwner: a popup takes the lift, so no device stays pressed and no song jumps
    {
        rackTouch_ = {};
        dropDeck();
    }
    bool holdsTrack() const override { return true; }
    bool mayLeave(std::string_view) override // LeaveGuard: another page takes it
    {
        dropDeck();
        return true;
    }

private:
    static inline int s_returnFocus = -1; // rt-ok: message thread; the module page opened last (BACK lands on it)
    // rt-ok: message thread. That item's card id when it is a card: a track picked on the page may lay its cards out
    // differently (an EXTERNAL MIDI track's MIXER and DEVICE CHAIN sit at other indexes), so BACK finds the card by id.
    static inline std::string_view s_returnCard {};

    static void rememberReturn(int item, std::string_view card = {}) noexcept
    {
        s_returnFocus = item;
        s_returnCard = card;
    }
    int returnFocus() const noexcept
    {
        if (! s_returnCard.empty())
        {
            const auto& cards = chain().cards;
            for (int s = 0; s < kCards; ++s)
                if (cards[static_cast<std::size_t>(s)].id == s_returnCard && focusable(kCard0 + s))
                    return kCard0 + s;
            return chain().openFocus;
        }
        return s_returnFocus >= 0 && focusable(s_returnFocus) ? s_returnFocus : chain().openFocus;
    }
    static constexpr int kPluginMode = 4, kDeckMode = 5; // TrackInfo trackMode: PLUGIN, DECK
    static constexpr int kCueAction = 1;                 // of a deck's header

    const DeckView* deck() const { return host_ != nullptr ? host_->viewAs<DeckView>(kDeckView) : nullptr; }
    // The song under a finger, the pad and CUE, which act for as long as they are held.
    bool touchDeck(int phase, float x, float y, double nowMs, double ms)
    {
        const auto* v = deck();
        auto& wave = deckDisplay_.wave();
        if (phase == touch::kDown)
        {
            if (contains(actionRect(kCueAction), x, y))
            {
                focus_ = kCueAction;
                bindFocused();
                activate(kCueAction);
                return true;
            }
            const auto hit = deckPad_.press(x, y, nowMs, ms);
            if (hit == DeckPadCard::Hit::Name && focus_ == kDeckPadItem)
            {
                activate(kDeckPadItem);
                return true;
            }
            const bool song = hit == DeckPadCard::Hit::Nothing && contains(DeckDisplay::kArea, x, y);
            if (hit == DeckPadCard::Hit::Nothing && ! song)
                return false;
            if (song && v != nullptr)
                wave.press(*v, x, y,
                           v->ready() && contains(wave.wholeHit(), x, y) ? DeckWave::Grip::Aim : DeckWave::Grip::Rest,
                           nowMs);
            focusedDown_ = focus_ == kDeckItem;
            focus_ = song ? kDeckItem : kDeckPadItem;
            bindFocused();
            return true;
        }
        const bool lifted = phase == touch::kUp;
        if (cueHeld_)
        {
            if (lifted)
                endCue();
            return true;
        }
        if (lifted ? deckPad_.lift(ms) : deckPad_.drag(x, y, nowMs, ms))
            return true;
        if (wave.grip() == DeckWave::Grip::None)
            return false;
        if (! lifted && v != nullptr)
            wave.drag(*v, x, y, nowMs);
        else if (lifted && wave.lift() && (focusedDown_ || v == nullptr || v->state == DeckView::State::Empty))
            activate(kDeckItem); // a tap on the song that was selected already; without one it chooses the first
        return true;
    }
    void endCue()
    {
        cueHeld_ = false;
        host_->command({kDeckCue, 0});
    }
    void dropDeck() // the finger is gone, or goes on elsewhere
    {
        deckDisplay_.wave().drop();
        deckPad_.drop();
        if (cueHeld_)
            endCue();
    }

    std::string_view boundKey(int column0) const noexcept
    {
        return boundStrip_ != nullptr && column0 >= 0 && column0 < base::kKnobs
                   ? boundStrip_->columns[static_cast<std::size_t>(column0)]
                   : std::string_view {};
    }

    int focusedCcPage() const noexcept
    {
        return boundFocus_ >= kCard0 && boundFocus_ < kSeqItem
                   ? chain().cards[static_cast<std::size_t>(boundFocus_ - kCard0)].port
                   : 0;
    }

    const Chain& chain() const noexcept
    {
        if (mode_ != kExternalMidi)
            return kChains[modeIndex(mode_)];
        if (host_ != nullptr && audioIn(state().selectedTrack) != 0) // AUDIO IN plays: the regular MIXER
            return kChains[as1_ ? kAs1AudioChain : kMidiAudioChain];
        return kChains[as1_ ? kAs1Chain : kExternalMidi];
    }
    // The MIXER card shows the MIDI mixer (an EXTERNAL MIDI track without AUDIO IN), else the track's meters.
    bool midiMix() const noexcept
    {
        const auto& cards = chain().cards;
        return std::any_of(cards.begin(), cards.end(), [](const Card& cd) { return cd.strip == &kMidiMixStrip; });
    }
    UiState& state() const noexcept { return host_->state(); }
    bool compactCards() const noexcept { return ! chain().cards[kCardSlots - 1].id.empty(); }
    bool hasRack() const noexcept { return mode_ == 0 || mode_ == 2 || mode_ == kExternalMidi || mode_ == kPluginMode || mode_ == kDeckMode; }
    // The DEVICE CHAIN: its card (kCard0 + rackCard() is its item) and the first of the three places it spans.
    int rackCard() const noexcept { return mode_ == kExternalMidi ? kMidiRackCard : 2; }
    RectF rackRect() const noexcept
    {
        if (mode_ == kExternalMidi)
            return midiCardRect(kMidiRackCard);
        if (mode_ == kDeckMode)
            return kDeckChain;
        const auto first = ModuleCard::rect(rackCard(), compactCards());
        const auto last = ModuleCard::rect(rackCard() + 2, compactCards());
        return {first.x, first.y, last.right() - first.x, first.h};
    }
    // Where card `s` is drawn and touched (w 0: nowhere, a place past the row).
    RectF cardRect(int s) const noexcept
    {
        if (mode_ == kExternalMidi)
            return midiCardRect(s);
        if (mode_ == kDeckMode)
        {
            if (s == rackCard())
                return kDeckChain;
            const auto thumb = chain().cards[static_cast<std::size_t>(s)].thumb;
            return thumb == Thumb::Mixer ? kDeckMixer : thumb == Thumb::Lfo ? kDeckLfo : RectF {};
        }
        if (s >= kCardSlots)
            return {};
        auto r = ModuleCard::rect(s, compactCards());
        const auto& cards = chain().cards;
        if (cards[static_cast<std::size_t>(s)].thumb == Thumb::Mixer)
            r.w = kMixerW;
        else if (s > 0 && cards[static_cast<std::size_t>(s - 1)].thumb == Thumb::Mixer)
        {
            r.x -= kMixerFreed;
            r.w += kMixerFreed;
        }
        return r;
    }
    // Every card but the DEVICE CHAIN (drawRack) and the empty places under it.
    bool drawsCard(int s) const noexcept
    {
        const auto r = cardRect(s);
        if (r.w <= 0 || s == rackCard())
            return false;
        const auto rack = rackRect();
        return ! chain().cards[static_cast<std::size_t>(s)].id.empty() || r.right() <= rack.x ||
               r.x >= rack.right();
    }

    bool hasLowChip() const noexcept { return mode_ == kExternalMidi || mode_ == kDeckMode; }
    RectF namePanel() const noexcept
    {
        const auto row = hasLowChip() ? kNameRowShort : kNameRow;
        return {row.x + 4, row.y, row.w - 8, row.h};
    }

    void glassPanels(DrawList& dl, const tk::Palette& p, int track) const
    {
        theme::cloud::Panels glass;
        const auto add = [&](RectF r) { glass.add(r, draw::cloudRadius(r, tk::radiusM)); };
        const auto& c = chain();
        if (state().tracks[static_cast<std::size_t>(track - 1)].loading < 0)
            glass.add(namePanel(), 14);
        glass.add(kMuteMode, 12);
        if (mode_ == kExternalMidi)
            glass.add(kSynthPreset, 12);
        if (hasLowChip())
            glass.add(kLowChip, 12);
        if (mode_ == kPluginMode)
            add(kFreeze);
        for (int slot = 0; slot < static_cast<int>(c.actions.size()); ++slot)
            if (c.actions[static_cast<std::size_t>(slot)].kind != AK::None)
                add(actionRect(slot));
        for (int slot = 0; slot < kCards; ++slot)
            if (drawsCard(slot))
                add(cardRect(slot));
        if (hasRack())
            add(rackRect());
        if (mode_ == kExternalMidi)
            add(kMidiXy);
        if (mode_ == kDeckMode)
            add(kDeckSequence);
        else if (c.sequence)
        {
            add(sequenceRect());
            add(generateRect());
            if (midiFx() != nullptr)
                for (int slot = 0; slot < kMidiFxSlots; ++slot)
                    add(midiFxTile(slot));
            add(motionRect());
            if (mode_ == kPluginMode)
            {
                add(kThruRect);
                add(kCaptureRect);
                add(kModeRect);
            }
            else if (mode_ == kExternalMidi)
            {
                add(kNotesToRect);
                add(kPartChRect);
            }
        }
        else
        {
            add(kSequenceRow);
            add(kMotion);
        }
        glass.draw(dl, p.onAccent);
    }

    std::array<int, 2> mixerLevel() const noexcept
    {
        const auto& level = host_->feeds().track(state().selectedTrack);
        const auto halfDb = [](float db) { return static_cast<int>(std::lround(2 * std::clamp(db, kMixerFloorDb, 0.0f))); };
        return {halfDb(level.db[0]), halfDb(level.db[1])};
    }

    RectF itemRect(int i) const noexcept
    {
        if (i == kCard0 + rackCard())
            return rackRect();
        return i < kCard0           ? actionRect(i)
               : i == kSeqItem      ? sequenceRect()
               : i == kGenerateItem ? generateRect()
               : i == kDeckItem     ? DeckDisplay::kArea
               : i == kDeckPadItem  ? kDeckPad
               : i == kMidiXyItem   ? kMidiXy
               : i >= kMidiFx0      ? midiFxTile(i - kMidiFx0)
               : i == kThruItem     ? kThruRect
               : i == kCaptureItem  ? kCaptureRect
               : i == kModeItem     ? kModeRect
               : i == kNotesToItem  ? kNotesToRect
               : i == kPartChItem   ? kPartChRect
               : i == kMotionItem   ? motionRect()
               : i == kMuteItem     ? kMuteModeHit
               : i == kFreezeItem   ? kFreeze
               : i == kNameItem     ? (hasLowChip() ? kNameHitShort : kNameHit)
               : i == kAudioInItem || i == kDeckStopItem ? kLowChipHit
               : i == kSynthItem    ? kSynthPreset
                                    : cardRect(i - kCard0);
    }
    bool focusable(int i) const noexcept
    {
        const auto& c = chain();
        if (i < 0 || i > kLastItem || frozenHeld(i))
            return false;
        if (i == kFreezeItem)
            return mode_ == kPluginMode && freezeState() != PluginFreezeState::Empty;
        if (i == kMuteItem || i == kNameItem)
            return true;
        if (i == kThruItem || i == kCaptureItem || i == kModeItem)
            return mode_ == kPluginMode;
        if (i == kSynthItem || i == kAudioInItem || i == kMidiXyItem || i == kNotesToItem || i == kPartChItem)
            return mode_ == kExternalMidi;
        if (i == kDeckItem || i == kDeckPadItem || i == kDeckStopItem)
            return mode_ == kDeckMode;
        if (i >= kMidiFx0)
            return midiFx() != nullptr;
        if (i < kCard0)
            return c.actions[static_cast<std::size_t>(i)].kind != AK::None;
        if (i == kSeqItem && mode_ == kDeckMode)
            return true;
        if (i == kSeqItem || i == kGenerateItem || i == kMotionItem)
            return c.sequence;
        const auto& cd = c.cards[static_cast<std::size_t>(i - kCard0)];
        return ! cd.id.empty() && ! cd.disabled;
    }
    // The rotary visits the items in kFocusOrder. On the DEVICE CHAIN it stops on each place of the chain first (every
    // device, then the place to add one) and only past its first or last place goes on to the item beside it.
    void moveFocus(int d)
    {
        constexpr int n = static_cast<int>(std::size(kFocusOrder));
        const int dir = d > 0 ? 1 : -1;
        int at = 0; // focus_'s place in kFocusOrder
        while (at < n && kFocusOrder[at] != focus_)
            ++at;
        if (at == n)
            at = 0;
        for (int k = 0; k < std::abs(d); ++k)
        {
            if (rackFocused())
            {
                const int stops = rackStops();
                rackCursor_ = std::clamp(rackCursor_, 0, stops - 1);
                if (rackCursor_ + dir >= 0 && rackCursor_ + dir < stops)
                {
                    rackCursor_ += dir;
                    revealRackCursor();
                    continue;
                }
            }
            int next = at;
            do
                next += dir;
            while (next >= 0 && next < n && ! focusable(kFocusOrder[next]));
            if (next < 0 || next >= n)
                break;
            at = next;
            focus_ = kFocusOrder[at];
            if (rackFocused()) // entering the chain: its first place from before it, its last from after it
            {
                rackCursor_ = dir > 0 ? 0 : rackStops() - 1;
                revealRackCursor();
            }
        }
        focus_ = kFocusOrder[at];
    }

    // SHIFT + turn: the first item of the next line of the screen (header, actions, cards, sequence), or of the focus's
    // own line and then the one before it. Past the last line, its last item.
    void moveLine(int d)
    {
        constexpr int n = static_cast<int>(std::size(kFocusOrder));
        const auto line = [](int at)
        {
            const auto item = kFocusOrder[at];
            return at < kActionsAt ? 0 : item < kCard0 ? 1 : (item < kSeqItem || item == kMidiXyItem) ? 2 : 3;
        };
        const auto takesFocus = [this](int at) { return focusable(kFocusOrder[at]); };
        int at = 0;
        while (at < n - 1 && kFocusOrder[at] != focus_)
            ++at;
        const auto begins = [&](int item)
        {
            for (int k = item - 1; k >= 0 && line(k) == line(item); --k)
                if (takesFocus(k))
                    return false;
            return true;
        };
        if (d < 0 && rackFocused() && rackCursor_ > 0 && begins(at)) // the chain is its line's first card (THRU)
        {
            rackCursor_ = 0;
            revealRackCursor();
            ++d;
        }
        at = fastScroll(at, d, 0, n, n, takesFocus, begins);
        if (focus_ == kFocusOrder[at])
            return;
        focus_ = kFocusOrder[at];
        if (rackFocused())
        {
            rackCursor_ = 0;
            revealRackCursor();
        }
    }

    const StripSpec* stripOf(int i) const
    {
        const auto& c = chain();
        if (i < 0)
            return nullptr;
        if (i < kCard0)
        {
            const auto* s = c.actions[static_cast<std::size_t>(i)].strip;
            return s == &kPluginStrip ? knobs_.strip() : s;
        }
        if (i == kSeqItem)
            return mode_ == kDeckMode ? &kDeckStrip : &kSeqStrip;
        if (i == kGenerateItem)
            return &kGenerateStrip;
        if (i == kMotionItem)
            return &kMotionStrip;
        if (i == kMuteItem)
            return &kMuteModeStrip;
        if (i == kFreezeItem)
            return nullptr;
        if (i == kNameItem)
            return &kNameStrip;
        if (i == kSynthItem || (i >= kMidiXyItem && i < kMidiFx0))
            return nullptr;
        if (i == kAudioInItem)
            return &kAudioInStrip;
        if (i == kDeckStopItem)
            return &kDeckStopStrip;
        if (i == kDeckItem)
            return &kDeckStrip;
        if (i == kDeckPadItem)
            return &kDeckPadStrip;
        if (i >= kMidiFx0)
            return midiFxKnobs_.strip(i - kMidiFx0);
        const auto& cd = c.cards[static_cast<std::size_t>(i - kCard0)];
        return cd.strip == &kPluginStrip ? knobs_.strip() : cd.strip;
    }
    // The plug-in's strip follows its page: a new page is a new strip object (PluginKnobs::strip).
    bool pluginFocused() const noexcept
    {
        if (focus_ < 0 || focus_ >= kSeqItem)
            return false;
        const auto& c = chain();
        return focus_ < kCard0 ? c.actions[static_cast<std::size_t>(focus_)].strip == &kPluginStrip
                               : c.cards[static_cast<std::size_t>(focus_ - kCard0)].strip == &kPluginStrip;
    }
    void bindFocused() const
    {
        const StripSpec* plugin = pluginFocused() ? knobs_.strip() : nullptr;
        // A MIDI FX tile follows its slot (a new effect, SYNC / MODE): a new strip object (MidiFxKnobs).
        const StripSpec* midi = focus_ >= kMidiFx0 && midiFx() != nullptr ? midiFxKnobs_.strip(focus_ - kMidiFx0) : nullptr;
        // The chain's device under the rotary: its six knobs, as the rack page binds them (a new strip object when
        // the device, its effect or its keys change).
        const StripSpec* device = deviceStrip();
        if (focus_ == boundFocus_ && plugin == boundPlugin_ && midi == boundMidiFx_ && device == boundDevice_)
            return;
        boundFocus_ = focus_;
        boundPlugin_ = plugin;
        boundMidiFx_ = midi;
        boundDevice_ = device;
        boundStrip_ = plugin != nullptr ? plugin : (midi != nullptr ? midi : (device != nullptr ? device : stripOf(focus_)));
        host_->bindStrip(boundStrip_);
    }
    // UI-221: the bypass of a card (a parameter or an FX slot); empty = not bypassable. A MIDI / AS-1 track bypasses
    // CC1, CC2 and LFO alone (the manual's BYPASS button, p.36): NOTE is not a bypassable module.
    std::string_view bypassId(int i) const noexcept
    {
        if (i < kCard0 || i >= kSeqItem)
            return {};
        const auto id = chain().cards[static_cast<std::size_t>(i - kCard0)].id;
        if (id == "playback")
            return "playback.bypass";
        if (id == "ampEnvelope")
            return "env.bypass";
        if (id == "plugin")
            return "plugin.bypass";
        if (id == "lfo")
            return "lfo.bypass";
        if (id == "cc1")
            return "midi.cc1Bypass";
        if (id == "cc2")
            return "midi.cc2Bypass";
        if (id == "cc3")
            return "midi.cc3Bypass";
        if (id == "cc4")
            return "midi.cc4Bypass";
        return {};
    }
    bool bypassedCard(int i) const
    {
        const auto id = bypassId(i);
        return ! id.empty() && trackFlag(*host_, id, state().selectedTrack);
    }
    bool bypassable(int i) const
    {
        const auto id = bypassId(i);
        return ! id.empty() && host_->values().spec(id) != nullptr;
    }
    bool toggleBypass(int i, bool shiftTap = false)
    {
        if (! state().bypassMode && ! shiftTap)
            return false;
        if (i >= kMidiFx0)
        {
            const auto* v = midiFx();
            if (v == nullptr || v->slots[static_cast<std::size_t>(i - kMidiFx0)].type == 0)
                return false;
            host_->command({"midiFx.toggleBypass", i - kMidiFx0});
            return true;
        }
        if (! bypassable(i))
            return false;
        const auto id = bypassId(i);
        setTrackParam(*host_, id, state().selectedTrack, bypassedCard(i) ? 0.0f : 1.0f);
        return true;
    }

    void activate(int i)
    {
        if (! focusable(i))
            return;
        if (i == kFreezeItem)
        {
            host_->command({"plugin.freeze", state().scene - 1, state().selectedTrack - 1, state().pattern - 1});
            return;
        }
        if (toggleBypass(i))
            return; // BYPASS mode: the push toggles the module's bypass (UI-221)
        focus_ = i;
        const auto& c = chain();
        const int t = state().selectedTrack;
        if (i == kMuteItem) // MUTE MODE: STOP SOUND ↔ STOP STEPS
        {
            const bool steps = ! trackFlag(*host_, "track.muteMode", t);
            setTrackParam(*host_, "track.muteMode", t, steps ? 1.0f : 0.0f);
            // The button reads like a mute of its own: say what it changed.
            host_->showToast(steps ? "STOP STEPS: MUTE stops only the steps" : "STOP SOUND: MUTE silences the track");
            return;
        }
        if (i == kNameItem)
        {
            askName();
            return;
        }
        if (i == kSynthItem)
        {
            host_->command({kSynthPresetCommand});
            return;
        }
        if (i == kAudioInItem) // AUDIO IN: OFF → IN 1-2 → IN 1 → IN 2 → OFF
        {
            setTrackParam(*host_, "track.synthInput", t, static_cast<float>((audioIn(t) + 1) % (kAudioInMax + 1)));
            return;
        }
        if (i == kDeckStopItem)
        {
            const bool follows = ! followsStop(t);
            setTrackParam(*host_, kDeckFollowStopKey, t, follows ? 1.0f : 0.0f);
            host_->showToast(follows ? "STOP stops this deck too" : "This deck plays on when you press STOP");
            return;
        }
        const DeckView* const song = deck();
        const bool noSong = mode_ == kDeckMode && (song == nullptr || song->state == DeckView::State::Empty);
        if (i == kDeckItem || i == kDeckPadItem || (noSong && i < kCard0)) // a page; without a song, one is chosen first
        {
            if (host_->open(i == kDeckPadItem ? kDeckXyScreen : noSong ? std::string_view("track.browse") : kDeckScreen))
                rememberReturn(i);
            return;
        }
        if (i == kModeItem)
        {
            pickCaptureMode(*host_);
            return;
        }
        if (i == kPartChItem)
        {
            pickPartChannel(*host_);
            return;
        }
        if (i == kThruItem || i == kCaptureItem || i == kNotesToItem)
        {
            pickPluginRoute(*host_, static_cast<std::uint16_t>(t - 1), i == kCaptureItem, i == kNotesToItem);
            return;
        }
        if (i == kMidiXyItem)
        {
            if (host_->open("track.midiXy"))
                rememberReturn(i);
            return;
        }
        if (i >= kMidiFx0) // the MIDI FX page on this slot
        {
            host_->command({"midiFx.select", i - kMidiFx0});
            if (host_->open("track.midiFx"))
                rememberReturn(i);
            return;
        }
        if (i < kCard0)
        {
            const auto& a = c.actions[static_cast<std::size_t>(i)];
            if (a.kind == AK::Toggle && ! a.binds.empty())
                setTrackParam(*host_, a.binds, t, trackFlag(*host_, a.binds, t) ? 0.0f : 1.0f);
            else if (a.runs.id == kDeckSyncKey)
                host_->command({kDeckSyncKey, song != nullptr && song->sync ? 0 : 1});
            else if (! a.runs.id.empty())
                cueHeld_ = host_->command(a.runs) && a.runs.id == kDeckCue; // until it is let go
            else if (! a.opens.empty())
                host_->open(a.opens);
            return;
        }
        if (bypassedCard(i))
            return; // BYPASS OFF: a bypassed module's setting screen does not open (the manual's BYPASS button, p.36)
        auto opens = i == kSeqItem        ? std::string_view("track.sequence")
                     : i == kGenerateItem ? std::string_view("track.generate")
                     : i == kMotionItem   ? std::string_view("track.motion")
                                          : c.cards[static_cast<std::size_t>(i - kCard0)].opens;
        if (opens == "track.plugin" && ! holdsPlugin())
        {
            host_->open("plugin.select"); // the picker stays on this screen, with no return focus to save
            return;
        }
        if (opens == "track.rack") // the place under the rotary, as a tap on it: open the device, or add one
        {
            const auto* v = rackView();
            const auto slots = deviceChain(v, base::FxScope::Track);
            rackCursor_ = std::clamp(rackCursor_, 0, rackStops() - 1);
            const auto slot = slots[static_cast<std::size_t>(rackCursor_)];
            const bool empty = fxIsNone(fxSlotOf(v, slot).effect);
            if (! empty && state().bypassMode)
                host_->command({"fx.toggleBypass", static_cast<int>(slot), state().scene - 1, state().selectedTrack - 1});
            else
                openRack(slot, empty);
            return;
        }
        if (! opens.empty() && host_->open(opens))
            rememberReturn(i, i >= kCard0 && i < kCard0 + kCards ? chain().cards[static_cast<std::size_t>(i - kCard0)].id
                                                                  : std::string_view {}); // BACK lands on this module
    }

    const FxSlotsView* rackView() const { return host_->viewAs<FxSlotsView>("fx.slots"); }

    // --- The rotary on the DEVICE CHAIN: a cursor on one of its places ----------------------------------------------
    bool rackFocused() const noexcept { return focus_ == kCard0 + rackCard(); }
    int rackStops() const
    {
        const auto* v = rackView();
        return rackLayout(v, deviceChain(v, base::FxScope::Track)).count;
    }
    // The place of a slot in the chain's order (0 when it is not one of the places shown).
    int rackPosition(FxSlot slot) const
    {
        const auto* v = rackView();
        const auto slots = deviceChain(v, base::FxScope::Track);
        const int stops = rackLayout(v, slots).count;
        for (int i = 0; i < stops; ++i)
            if (slots[static_cast<std::size_t>(i)] == slot)
                return i;
        return 0;
    }
    // The cursor's place in the clamped range, or -1 while the chain does not hold the focus.
    int rackCursor() const
    {
        return rackFocused() ? std::clamp(rackCursor_, 0, rackStops() - 1) : -1;
    }
    // Scrolls the chain the least that shows the whole of the cursor's place.
    void revealRackCursor()
    {
        const auto* v = rackView();
        const auto layout = rackLayout(v, deviceChain(v, base::FxScope::Track));
        const float from = kChipPitch * static_cast<float>(rackCursor_), to = from + kChipWidth;
        const float width = layout.right() - layout.left();
        float scroll = layout.scroll;
        if (from < scroll)
            scroll = from;
        else if (to > scroll + width)
            scroll = to - width;
        rackScroll_ = std::clamp(scroll, 0.0f, layout.limit());
    }
    // The strip of the device under the cursor (null: the chain is not focused, or the cursor is on a place to add a
    // device). Double-buffered: a device, effect, SYNC or plug-in page that changes the keys is a new strip object, so
    // the shell rebinds; the same keys keep the same object, so a turn never rebinds the knob it turns.
    const StripSpec* deviceStrip() const
    {
        const int at = rackCursor();
        if (at < 0)
            return nullptr;
        const auto* v = rackView();
        const auto slot = deviceChain(v, base::FxScope::Track)[static_cast<std::size_t>(at)];
        const auto& sv = fxSlotOf(v, slot);
        if (fxIsNone(sv.effect))
            return nullptr;
        const auto name = sv.name.empty() ? sv.effect : sv.name;
        FixedText<64> tab, shiftTab; // lint-ok: text size. "DEVICE 2 · NAME"
        tab.format("DEVICE %d \xC2\xB7 %.*s", at + 1, static_cast<int>(name.size()), name.data());
        const bool hasShift = std::any_of(sv.shiftColumns.begin(), sv.shiftColumns.end(),
                                          [](std::string_view k) { return ! k.empty(); });
        if (hasShift)
            shiftTab.format("DEVICE %d \xC2\xB7 SHIFT", at + 1);
        const auto shiftFine = hasShift ? sv.shiftFine : std::uint8_t {0};
        const auto& cur = deviceStrips_[deviceStripIndex_];
        if (deviceTabs_[deviceStripIndex_].view() == tab.view() && deviceShiftTabs_[deviceStripIndex_].view() == shiftTab.view() &&
            cur.columns == sv.columns && cur.shiftColumns == sv.shiftColumns && cur.shiftFine == shiftFine)
            return &cur;
        deviceStripIndex_ ^= 1;
        auto& next = deviceStrips_[deviceStripIndex_];
        deviceTabs_[deviceStripIndex_] = tab;
        deviceShiftTabs_[deviceStripIndex_] = shiftTab;
        next.tab = deviceTabs_[deviceStripIndex_].view();
        next.columns = sv.columns;
        next.groupMask = 0;
        next.shiftColumns = sv.shiftColumns;
        next.shiftTab = hasShift ? deviceShiftTabs_[deviceStripIndex_].view() : std::string_view {};
        next.shiftFine = shiftFine;
        return &next;
    }

    void openRack(FxSlot slot, bool add)
    {
        auto* host = host_;
        state().rackSlot = slot;
        rememberReturn(kCard0 + rackCard(), kDeviceRack.id);
        if (host->open("track.rack") && add)
            host->open("fx.select");
    }

    struct RackTouch
    {
        bool active = false, dragged = false, grip = false, shift = false;
        int scene = 0, track = 0, position = -1, target = -1;
        float x = 0, y = 0, scroll = 0;
        std::uint32_t revision = 0;
    };
    struct RackLayout
    {
        RectF panel;
        int count = 1, occupied = 0;
        float scroll = 0;
        bool slim() const { return panel.h < ModuleCard::kH; } // the title beside the devices, not over them
        float left() const { return panel.x + (slim() ? kDeckChainText : ModuleCard::kInset); }
        float right() const { return panel.right() - ModuleCard::kInset; }
        float limit() const { return std::max(0.0f, kChipPitch * static_cast<float>(count) - kChipGap - (right() - left())); }
        RectF chip(int i) const
        {
            const float x = left() + kChipPitch * static_cast<float>(i) - scroll;
            return slim() ? RectF {x, panel.y + ModuleCard::kInset, kChipWidth, panel.h - 2 * ModuleCard::kInset}
                          : RectF {x, panel.y + ModuleCard::kThumbY, kChipWidth, kChipHeight};
        }
        int position(float x) const { return std::clamp(static_cast<int>((x - left() + scroll) / kChipPitch), 0, count - 1); }
    };
    RackLayout rackLayout(const FxSlotsView* v, std::span<const FxSlot> slots) const
    {
        RackLayout layout{rackRect()};
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (! fxIsNone(fxSlotOf(v, slots[i]).effect))
            {
                ++layout.occupied;
                layout.count = std::min(static_cast<int>(i) + 2, static_cast<int>(slots.size()));
            }
        layout.scroll = std::clamp(rackScroll_, 0.0f, layout.limit());
        return layout;
    }

    bool touchRack(int phase, float x, float y)
    {
        const auto* v = rackView();
        const auto slots = deviceChain(v, base::FxScope::Track);
        auto layout = rackLayout(v, slots);
        const int pos = layout.position(x);
        const auto r = layout.chip(pos);
        const auto revision = v ? v->changes : 0;
        if (phase == touch::kDown)
        {
            const bool device = ! fxIsNone(fxSlotOf(v, slots[static_cast<std::size_t>(pos)]).effect);
            // SHIFT + tap acts on a device alone, so the gap right of it counts too: a finger 5 px off means the device.
            const RectF target {r.x, r.y, device && state().shift ? kChipPitch : r.w, r.h};
            const bool hit = x >= layout.left() && x < layout.right() && contains(target, x, y);
            const bool grip = hit && device && x < r.x + kChipGripWidth && y < r.y + kChipGripHeight;
            rackTouch_ = {true, false, grip, state().shift, state().scene, state().selectedTrack,
                          hit ? pos : -1, -1, x, y, layout.scroll, revision};
            return true;
        }
        if (! rackTouch_.active)
            return false;
        if (state().scene != rackTouch_.scene || state().selectedTrack != rackTouch_.track ||
            revision != rackTouch_.revision)
        {
            rackTouch_ = {};
            return true;
        }
        const float dx = x - rackTouch_.x, dy = y - rackTouch_.y;
        rackTouch_.dragged |= touch::pastTap(dx, dy);
        if (rackTouch_.dragged)
        {
            if (rackTouch_.grip)
            {
                // Edge distance controls the reveal, so even a single drag event can reach the last device.
                if (contains(layout.panel, x, y))
                {
                    constexpr float margin = 48;
                    const float left = std::clamp((layout.left() + margin - x) / margin, 0.0f, 1.0f);
                    const float right = std::clamp((x - layout.right() + margin) / margin, 0.0f, 1.0f);
                    if (dx < -kRevealSlop)
                        layout.scroll = std::min(layout.scroll, rackTouch_.scroll * (1 - left));
                    else if (dx > kRevealSlop)
                        layout.scroll = std::max(layout.scroll, rackTouch_.scroll + (layout.limit() - rackTouch_.scroll) * right);
                    rackScroll_ = layout.scroll;
                }
                rackTouch_.target = contains(layout.panel, x, y) ? layout.position(x) : -1;
                // The trailing ADD tile is the end of the populated chain.
                if (rackTouch_.target == layout.count - 1 &&
                    fxIsNone(fxSlotOf(v, slots[static_cast<std::size_t>(rackTouch_.target)]).effect))
                    --rackTouch_.target;
            }
            else // the chain follows the finger from where the touch became a swipe, so it does not jump by the slop
            {
                const float travel = dx > kDragSlop ? dx - kDragSlop : dx < -kDragSlop ? dx + kDragSlop : 0.0f;
                rackScroll_ = std::clamp(rackTouch_.scroll - travel, 0.0f, layout.limit());
            }
        }
        if (phase != touch::kUp)
            return true;
        const auto gesture = rackTouch_;
        rackTouch_ = {};
        if (gesture.dragged)
        {
            if (gesture.grip && gesture.target >= 0 && gesture.target != gesture.position)
                host_->command({"fx.placeDevice", static_cast<int>(slots[static_cast<std::size_t>(gesture.position)]),
                                static_cast<int>(slots[static_cast<std::size_t>(gesture.target)])});
            return true;
        }
        // A tap acts where the finger went down (inside the panel): the lift may have wandered past its edge.
        if (gesture.position < 0)
        {
            if (! gesture.shift) // SHIFT + tap bypasses a device: one that misses them all does nothing
                openRack(slots.front(), false);
            return true;
        }
        const auto slot = slots[static_cast<std::size_t>(gesture.position)];
        const bool empty = fxIsNone(fxSlotOf(v, slot).effect);
        if (! empty && (gesture.shift || state().bypassMode))
            return host_->command({"fx.toggleBypass", static_cast<int>(slot), state().scene - 1, state().selectedTrack - 1});
        openRack(slot, empty);
        return true;
    }

    void drawRack(DrawList& dl, const UiContext& ctx, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto* v = rackView();
        const auto slots = deviceChain(v, base::FxScope::Track);
        const auto layout = rackLayout(v, slots);
        const auto panel = layout.panel;
        const int cursor = state().stepHeld == 0 ? rackCursor() : -1;
        const bool focused = focus_ == kCard0 + rackCard();
        draw::panelFace(dl, p, panel, p.surface2, tk::radiusM, p.cloudPop && focused);
        const bool classic = p.classic && ! p.driftos;
        if (focused && ! classic)
            draw::focusRing(dl, p, panel, tk::radiusM);
        const float titleY = panel.y + (p.cloudPop ? 22 + capMidAboveCentre(TextStyleId::Label) : 21);
        dl.text(panel.x + (p.cloudPop ? 18 : 12), titleY, Align::Left, TextStyleId::Label, p.text1, "DEVICE CHAIN");
        char count[16]; // lint-ok: text size. Device count and capacity.
        std::snprintf(count, sizeof count, "%d / %d", layout.occupied, static_cast<int>(slots.size()));
        const bool slim = layout.slim();
        if (slim)
            dl.text(panel.x + 12, panel.y + 43, Align::Left, TextStyleId::Caption, p.text2, count);
        else
            dl.text(panel.right() - (p.cloudPop ? 18 : 12), titleY, Align::Right, TextStyleId::Caption, p.text2, count);
        for (int i = 0; i < layout.count; ++i)
        {
            const auto slot = slots[static_cast<std::size_t>(i)];
            const auto& sv = fxSlotOf(v, slot);
            const auto r = layout.chip(i);
            const float left = std::max(r.x, layout.left()), right = std::min(r.right(), layout.right());
            if (right - left < 3)
                continue;
            const RectF face{left, r.y, right - left, r.h};
            const bool empty = fxIsNone(sv.effect);
            if (empty)
                ModuleCard::emptyPlace(dl, ctx, face, tk::radiusS, true);
            else
            {
                draw::panelFace(dl, p, face, p.surface1, tk::radiusS);
                dl.stroke(face, sv.bypass ? p.warn : colour, 1, p.cloudPop ? draw::cloudRadius(face, tk::radiusS) : tk::radiusS);
            }
            // The place under the finger, or the one a dragged device goes to.
            if (rackTouch_.active &&
                (rackTouch_.dragged ? rackTouch_.grip && i == rackTouch_.target : i == rackTouch_.position))
                dl.stroke(face, p.accent, 3, tk::radiusS);
            else if (i == cursor && face.w == r.w) // the rotary's place: a push opens it (or adds a device there)
            {
                dl.stroke(face, p.accent, 2, tk::radiusS);
                ModuleCard::cornerTriangle(dl, face, p.accent);
            }
            const float centre = r.x + r.w / 2;
            if (empty)
            {
                if (slim)
                {
                    dl.text(centre - 18, r.y + r.h / 2, Align::Centre, TextStyleId::Title, p.accent, "+");
                    dl.text(centre + 10, r.y + r.h / 2, Align::Centre, TextStyleId::Caption, p.text2, "ADD");
                }
                else if (centre > left + 20 && centre < right - 20)
                {
                    dl.text(centre, r.y + 44, Align::Centre, TextStyleId::Title, p.accent, "+");
                    dl.text(centre, r.y + 84, Align::Centre, TextStyleId::Caption, p.text2, "ADD");
                }
                continue;
            }
            const auto ink = sv.bypass ? p.text3 : p.text1;
            if (r.x >= left && r.x + 48 <= right)
            {
                char number[] = {static_cast<char>('1' + i), 0};
                dl.text(r.x + 8, r.y + 15, Align::Left, TextStyleId::Caption, p.text2, number);
                for (int line = 0; line < 3; ++line)
                    dl.fill({r.x + 23, r.y + 9 + 4.0f * static_cast<float>(line), 18, 2}, p.text3);
                if (state().stepHeld > 0 && hasLock(sv.columns))
                    dl.fill({r.x + (slim ? 50.0f : 8.0f), r.y + (slim ? 9.0f : 28.0f), 8, 8}, p.mod, 2);
            }
            // The icon over the name, or at its upper right on a slim row, which has no room for it between.
            const RectF place = slim ? RectF {r.right() - 30, r.y + 3, 24, 24} : RectF {centre - 18, r.y + 34, 36, 36};
            if (sv.bypass)
            {
                // Leave the name, grip and step lock visible. A scrolling edge can show a shorter badge.
                const bool compact = slim || face.w < 76;
                const float width = compact ? 44.0f : 68.0f;
                const float x = slim ? r.right() - 6 - width : face.x + (face.w - width) / 2;
                if (x >= left + 4 && x + width <= right - 4)
                    ModuleCard::bypassBadge(dl, p, {x, place.y + (place.h - 22) / 2, width, 22}, compact);
            }
            else if (place.x >= left && place.right() <= right)
            {
                const auto icon = sv.icon.empty() ? iconIdFor(sv.effect) : sv.icon;
                if (const auto* pose = fxPose(slot))
                    EffectIcon::draw(dl, icon, place.x, place.y, place.w, ink, *pose);
                else
                    EffectIcon::draw(dl, icon, place.x, place.y, place.w, ink);
            }
            const auto name = sv.name.empty() ? sv.effect : sv.name;
            const float nameY = r.y + (slim ? 36.0f : 90.0f);
            if (face.w == r.w)
                TrackTile::drawName(dl, ctx, r.x + 5, nameY, r.w - 10, TextStyleId::Caption, ink, name);
            else if (right - left > 12)
                dl.text(r.x + 5, nameY, Align::Left, TextStyleId::Caption, ink, name, 0, {left + 3, right - 3});
        }
        if (layout.limit() > 0)
        {
            const float width = layout.right() - layout.left();
            const float scale = width / (layout.limit() + width);
            const float y = panel.bottom() - 7; // in the 10 lpx under the devices
            dl.fill({layout.left(), y, width, 3}, p.surface3);
            dl.fill({layout.left() + layout.scroll * scale, y, width * scale, 3}, p.text2);
        }
        // The diagonal crosses the end of the scrollbar and the last visible device.
        if (focused && classic)
            draw::focusRing(dl, p, panel, tk::radiusM);
    }
    RackTouch rackTouch_{};
    float rackScroll_ = 0;

    // The MIDI FX tiles' view: EXTERNAL MIDI and PLUGIN tracks (null: another type, or no app behind the screen).
    const MidiFxSlotsView* midiFx() const
    {
        if (host_ == nullptr || (mode_ != kExternalMidi && mode_ != kPluginMode) || ! chain().sequence)
            return nullptr;
        const auto* v = host_->viewAs<MidiFxSlotsView>(kMidiFxView);
        return v != nullptr && v->takes ? v : nullptr;
    }
    RectF sequenceRect() const
    {
        if (mode_ == kDeckMode)
            return kDeckSequence;
        if (midiFx() == nullptr)
            return kSequence;
        return mode_ == kExternalMidi ? kExternalSequence : kSequenceMidiFx;
    }
    RectF generateRect() const
    {
        if (midiFx() == nullptr)
            return kGenerate;
        return mode_ == kExternalMidi ? kExternalGenerate : kGenerateMidiFx;
    }
    RectF midiFxTile(int slot) const noexcept
    {
        if (mode_ == kExternalMidi)
        {
            const auto r = slot == 0 ? kExternalGenerate : slot == 1 ? kNotesToRect : kPartChRect;
            return {slot == 0 ? r.right() + 8 : r.x, kSequenceRow.y, r.w, kSequenceRow.h};
        }
        const auto gen = kGenerateMidiFx;
        const float pitch = (kSequenceRow.right() - gen.right()) / kMidiFxSlots;
        return {gen.right() + 8 + pitch * static_cast<float>(slot), gen.y, pitch - 8, gen.h};
    }

    // A MIDI FX tile: "MIDI FX1", the effect's row name (NONE) and its values in short; BYPASS or the pattern's OFF in
    // warn at the right (the name in text-3 then); BYPASS mode: the warn outline on a slot that holds an effect.
    void midiFxTileDraw(DrawList& dl, const UiContext& ctx, const MidiFxSlotsView& v, int s) const
    {
        const auto& p = ctx.palette;
        const auto r = midiFxTile(s);
        const auto& slot = v.slots[static_cast<std::size_t>(s)];
        const bool focused = focus_ == kMidiFx0 + s && state().stepHeld == 0;
        const bool held = frozenHeld(kMidiFx0 + s); // disabled: the print holds what the slot did to the notes
        const auto* d = params::midifx::def(slot.type);
        draw::panelFace(dl, p, r, held ? p.surface1 : p.surface2, tk::radiusM, focused);
        dl.text(r.x + 10, r.y + 18, Align::Left, TextStyleId::Caption, held ? p.text3 : p.text2,
                kMidiFxTitles[static_cast<std::size_t>(s)]);
        if (d != nullptr && (slot.bypass || v.patternOff))
            dl.text(r.right() - 10, r.y + 18, Align::Right, TextStyleId::Caption, held ? p.text3 : p.warn,
                    slot.bypass ? std::string_view("BYPASS") : std::string_view("OFF"));
        const bool dim = held || d == nullptr || slot.bypass || v.patternOff;
        dl.text(r.x + 10, r.y + 46, Align::Left, TextStyleId::BodyStrong, dim ? p.text3 : p.text1,
                d == nullptr ? std::string_view("NONE") : d->rowName);
        if (d != nullptr)
        {
            auto& text = midiFxSummary_[static_cast<std::size_t>(s)];
            const int n = params::midifx::summary(text.data(), static_cast<int>(text.size()), d->type, slot.values);
            if (n > 0)
                dl.text(r.x + 10, r.y + 70, Align::Left, TextStyleId::Caption, dim ? p.text3 : p.text2, text.data());
        }
        if (state().bypassMode && d != nullptr && ! held)
            ModuleCard::outline(dl, p, r, p.warn, tk::radiusM);
        if (focused)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::focusCorner(dl, p, r);
        }
    }

    // The selected track holds a plug-in in this scene (installed or not).
    PluginFreezeState freezeState() const
    {
        const auto* value = host_->viewAs<PluginFreezeView>("plugin.freeze");
        return value ? value->state : PluginFreezeState::Empty;
    }

    bool hasFrozenClip() const
    {
        const auto state = freezeState();
        return state == PluginFreezeState::Frozen || state == PluginFreezeState::Missing;
    }

    bool isNoteCard(int i) const noexcept
    {
        return i >= kCard0 && i < kSeqItem && chain().cards[static_cast<std::size_t>(i - kCard0)].strip == &kNoteStrip;
    }

    // A frozen track's print holds its instrument and its notes until UNFREEZE: the PLUGIN card, PRESETS, SELECT
    // PLUGIN, SET SCALE, NOTE, SEQUENCE, GENERATE and the MIDI FX tiles are drawn disabled, the focus passes them and a
    // tap says why. FX, MIXER, LFO, MOTION, MOTION RECORD, MUTE MODE and the name stay live: they act on the print.
    bool frozenHeld(int i) const
    {
        if (mode_ != kPluginMode || ! hasFrozenClip())
            return false;
        const bool instrument = i >= kCard0 && i < kSeqItem &&
                                chain().cards[static_cast<std::size_t>(i - kCard0)].strip == &kPluginStrip;
        if (instrument || i == kSeqItem || i == kGenerateItem || isNoteCard(i) ||
            (i >= kMidiFx0 && i <= kLastItem && midiFx() != nullptr))
            return true;
        if (i < 0 || i >= kCard0)
            return false;
        const auto* strip = chain().actions[static_cast<std::size_t>(i)].strip;
        return strip == &kScaleStrip || strip == &kSelectPluginStrip || strip == &kPresetsStrip;
    }
    void settleFocus() const
    {
        if (frozenHeld(focus_))
            focus_ = kFreezeItem; // UNFREEZE (DETACH)
    }

    bool holdsPlugin() const
    {
        const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
        return v != nullptr && ! v->currentName.empty();
    }

    // TRACK NAME: the dialog of the name row (the shell's Dialog + keyboard, as SCENE NAME).
    void askName()
    {
        const int scene = state().scene - 1, track = (state().selectedTrack - 1) & (base::kTracks - 1);
        const auto& s = state().tracks[static_cast<std::size_t>(track)];
        DialogRequest r;
        r.title = "TRACK NAME";
        // The sample's name (the one the row falls back to) in the prompt, so an empty field says what it brings back.
        char prompt[96];
        std::snprintf(prompt, sizeof prompt, "TRACK %d%s%.*s", track + 1, s.sampleName.empty() ? "" : " \xC2\xB7 ",
                      static_cast<int>(std::min<std::size_t>(s.sampleName.size(), 64)), s.sampleName.data());
        r.prompt = prompt;
        r.text = std::string(s.ownName);
        char hint[64];
        std::snprintf(hint, sizeof hint, "Up to %d characters. Empty = the %s's name.", kTrackNameMax,
                      mode_ == kDeckMode ? "song" : "sample");
        r.hint = hint;
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"OK", ButtonStyle::Primary}};
        r.allowEmpty = true; // OK on an empty field: the sample's name again
        r.validate = [](std::string_view t) -> std::string
        {
            int chars = 0;
            for (const char c : t)
                chars += (static_cast<unsigned char>(c) & 0xC0u) != 0x80u ? 1 : 0; // lint-ok: UTF-8 lead bytes
            return chars > kTrackNameMax ? "Too long" : std::string();
        };
        r.onResult = [h = host_, scene, track](int button, std::string_view text)
        {
            const auto* v = h->viewAs<TrackNameView>(kTrackNameView);
            if (button == 1 && v != nullptr && v->setName)
                v->setName(scene, track, text);
        };
        host_->showDialog(std::move(r));
    }

    bool hasLock(std::span<const std::string_view> columns) const
    {
        for (const auto key : columns)
            if (! key.empty())
                if (const auto* spec = host_->values().spec(key); spec && spec->lockable)
                {
                    float value = 0;
                    if (host_->values().lockOf(key, state().trackScope(), state().heldPatternStep(), value))
                        return true;
                }
        return false;
    }
    std::uint8_t lockedCards() const
    {
        const auto& st = state();
        if (st.stepHeld <= 0)
            return 0;
        std::uint8_t mask = 0;
        const auto& c = chain();
        for (int s = 0; s < kCards; ++s)
        {
            const auto& cd = c.cards[static_cast<std::size_t>(s)];
            if (cd.strip && hasLock(cd.strip->columns))
                mask |= static_cast<std::uint8_t>(1u << s);
        }
        return mask;
    }

    ModuleCardModel card(int s, std::uint32_t colour, std::uint8_t lockMask) const
    {
        const auto& cd = chain().cards[static_cast<std::size_t>(s)];
        ModuleCardModel m;
        m.slot = s;
        m.compact = compactCards();
        m.at = cardRect(s);
        m.colour = colour;
        if (cd.thumb == Thumb::Mixer)
        {
            m.meterHalfDb = drawnMixerLevel_;
            m.midiMixer = cd.strip == &kMidiMixStrip;
            m.activity = drawnMidi_;
        }
        if (cd.id.empty())
        {
            m.state = ModuleCardModel::State::Empty;
            return m;
        }
        m.title = cd.title;
        const auto& st = state();
        if (cd.id == "plugin") // "PLUGIN : <name>" — the track's instrument in this scene
        {
            const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
            const auto name = v == nullptr || v->currentName.empty() ? std::string_view("NONE") : v->currentName;
            const char* status = drawnFreeze_ == PluginFreezeState::Missing  ? "MISSING WAV"
                                 : drawnFreeze_ == PluginFreezeState::Frozen ? "FROZEN"
                                                                             : "PLUGIN";
            const int lead = std::snprintf(pluginTitle_.data(), pluginTitle_.size(), "%s : ", status);
            std::snprintf(pluginTitle_.data() + lead, pluginTitle_.size() - static_cast<std::size_t>(lead), "%.*s",
                          static_cast<int>(name.size()), name.data());
            m.title = pluginTitle_.data();
            m.nameAt = static_cast<std::size_t>(lead); // the caption stays whole: "MISSING WAV : ", "FROZEN : "
            m.vacant = v == nullptr || v->currentName.empty();
        }
        const bool frozenWave = cd.id == "plugin" && drawnFreeze_ == PluginFreezeState::Frozen;
        m.thumb = frozenWave ? Thumb::Wave : cd.thumb;
        m.port = cd.port;
        m.state = cd.disabled || frozenHeld(kCard0 + s)      ? ModuleCardModel::State::Disabled
                  : focus_ == kCard0 + s && st.stepHeld == 0 ? ModuleCardModel::State::Focused
                                                             : ModuleCardModel::State::Rest;
        m.locked = (lockMask >> s & 1u) != 0;
        const int t = st.selectedTrack;
        if (m.thumb == Thumb::Wave)
        {
            view_ = sampleOf(*host_, t);
            if (! view_.empty())
            {
                m.wave = view_.overview;
                const double frames = static_cast<double>(view_.frames);
                const double start = std::clamp(static_cast<double>(trackParam(*host_, "playback.start", t)), 0.0,
                                                frames);
                const double len =
                    static_cast<double>(trackParam(*host_, "playback.length", t, static_cast<float>(frames)));
                m.waveFrom = start; // START is in frames (GRID SNAP only snaps the PLAYBACK flags)
                m.waveTo = std::min(frames, m.waveFrom + (len > 0 ? len : frames));
                if (frozenWave)
                {
                    const auto* clip = host_->viewAs<PluginFreezeView>("plugin.freeze");
                    m.waveFrom = clip->start;
                    m.waveTo = m.waveFrom + clip->length;
                }
                const float pos = host_->feeds().position(t);
                if (pos >= 0)
                    m.playhead = static_cast<float>((static_cast<double>(pos) * frames - m.waveFrom) /
                                                    std::max(1.0, m.waveTo - m.waveFrom));
            }
        }
        else if (cd.thumb == Thumb::Envelope) // the times as the AMP ENVELOPE page reads them (SYNC: at the tempo)
        {
            const auto ia = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.attack", t));
            const auto ih = env::clampIndex(env::EnvStage::Hold, trackParam(*host_, "env.hold", t, 128));
            const auto ir = env::clampIndex(env::EnvStage::Release, trackParam(*host_, "env.release", t));
            const bool sync = trackParam(*host_, "env.sync", t) >= 0.5f;
            const bool stockTiming = host_->values().stockEnvelopeTiming(st.trackScope(t));
            const double bpm = std::max(20.0, std::strtod(st.bpm.text, nullptr));
            auto& e = m.envelope;
            e.sync = sync;
            e.attackS = env::envSeconds(env::EnvStage::Attack, ia, sync, bpm, stockTiming);
            e.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
            e.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
            e.holdS = e.holdInf ? 0 : env::envSeconds(env::EnvStage::Hold, ih, sync, bpm, stockTiming);
            e.releaseS = e.releaseInf ? 0 : env::envSeconds(env::EnvStage::Release, ir, sync, bpm, stockTiming);
            if (amp2000::on(*host_, t)) // 2000 MODE: the 2000's times, as the strip's captions show them
            {
                namespace m2k = amp2000::m2k;
                const auto get = [&](std::string_view id, float fallback)
                { return trackParam(*host_, id, t, fallback); };
                const auto plan = m2k::plan(amp2000::setupOf(get));
                e.silent2000 = m2k::tooShort(amp2000::noteOf(get, sampleOf(*host_, t))); // the 30 ms rule
                const auto times = amp2000::timesOf(plan);
                e.attackS = static_cast<float>(plan.attackMs) / 1000.0f;
                e.releaseS = static_cast<float>(plan.decayMs) / 1000.0f;
                e.releaseInf = false;
                if (! e.holdInf) // START: the decay from the attack's end on the 10 ms timers (from the trigger)
                    e.holdS = std::max(times.attackS, times.decayStartS);
            }
        }
        m.bypassed = bypassedCard(kCard0 + s);
        m.bypassable = st.bypassMode && bypassable(kCard0 + s) && ! frozenHeld(kCard0 + s);
        return m;
    }

    void identity(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto& s = state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];
        auto textW = [&](std::string_view x)
        { return ctx.measure ? ctx.measure(TextStyleId::Caption, x) : 8.0f * static_cast<float>(x.size()); };
        auto badge = [&](float x, std::string_view text, std::uint32_t fill, std::uint32_t ink, float w)
        {
            if (w <= 0)
                w = textW(text) + 16;
            dl.fill({x, 173, w, 22}, fill, p.cloudPop ? 11 : tk::radiusXs);
            dl.text(x + w / 2, CapMid{184}, Align::Centre, TextStyleId::Caption, ink, text);
            return x + w + 6;
        };
        dl.fill({32, 172, 32, 24}, s.hasContent ? colour : padInk(*host_, t, true), p.cloudPop ? 12 : tk::radiusXs);
        char number[4];
        std::snprintf(number, sizeof number, p.noir ? "%02d" : "%d", t);
        dl.text(48, CapMid{184}, Align::Centre, TextStyleId::Label, theme::trackLabelInk(p, ! s.hasContent), number);
        float x = badge(72, kTypeBadges[modeIndex(mode_)], colour, theme::trackLabelInk(p), 0);
        if (mode_ == 0 && s.hasContent)
        {
            x = badge(x, s.stretchBadge, p.surface3, p.text2, 0);
            x = badge(x, s.loopGlyph, p.surface3, p.outlined ? padInk(*host_, t, true) : colour, 32);
        }
        if (mode_ == 2) // THRU input meters (horizontal, L / R), up to the MUTE MODE button
        {
            const float w = std::min(360.0f, kMuteMode.x - 40 - x);
            for (int k = 0; k < 2; ++k)
                dl.fill({x, 174 + 12.0f * static_cast<float>(k), w, 6}, p.surface3, 3);
            dl.text(x + w + 8, 183, Align::Left, TextStyleId::Caption, p.text3, "IN");
        }
        if (mode_ == kExternalMidi)
        {
            const auto* v = host_->viewAs<SynthPresetView>(kSynthPresetView);
            const auto name = v != nullptr ? v->name : std::string_view(as1_ ? "TORAIZ AS-1" : "Generic MIDI");
            constexpr std::string_view label = "SYNTH PRESET";
            const auto roomForName = kSynthPreset.w - textW(label) - 36;
            char nameBuffer[128];
            const auto shortName = TrackTile::middleTruncate(name, roomForName, TextStyleId::Caption, ctx.measure,
                                                           nameBuffer, sizeof nameBuffer);
            const bool focused = focus_ == kSynthItem;
            draw::panelFace(dl, p, kSynthPreset, p.surface2, p.cloudPop ? 12 : tk::radiusS, focused);
            dl.text(kSynthPreset.x + 10, CapMid{184}, Align::Left, TextStyleId::Caption, p.text2, label);
            dl.text(kSynthPreset.x + kSynthPreset.w - 14, CapMid{184}, Align::Right, TextStyleId::Caption, p.text1, shortName);
            if (focused)
                draw::focusRing(dl, p, kSynthPreset, p.cloudPop ? 12 : tk::radiusS);
        }
        if (mode_ == kPluginMode)
        {
            drawnFreeze_ = freezeState();
            const auto label = drawnFreeze_ == PluginFreezeState::Missing    ? "DETACH"
                               : drawnFreeze_ == PluginFreezeState::Frozen   ? "UNFREEZE"
                               : drawnFreeze_ == PluginFreezeState::Printing ? "CANCEL"
                                                                             : "FREEZE";
            Button::draw(
                dl, ctx, kFreeze,
                {label, ButtonStyle::Plain, drawnFreeze_ == PluginFreezeState::Empty, false, focus_ == kFreezeItem});
        }
        muteModeButton(dl, ctx, t);
        if (mode_ == kExternalMidi)
            audioInButton(dl, ctx, t);
        else if (mode_ == kDeckMode)
            headerChip(dl, ctx, kLowChip, kDeckStopItem, "STOP", followsStop(t) ? "ON" : "OFF", ! followsStop(t));
        if (s.loading >= 0) // UI-410: keep the measured progress below the wave
        {
            sampleWave_.draw(dl, p, ctx.nowMs, state().reduceMotion, {32, 198, 92, 24});
            dl.fill({32, 222, 536, 4}, p.surface3, 2);
            dl.fill({32, 222, std::max(4.0f, 536 * std::min(1.0f, s.loading)), 4}, p.accent, 2);
            return;
        }
        nameRow(dl, ctx, s);
        if (mode_ == kPluginMode && drawnFreeze_ == PluginFreezeState::Printing)
        {
            dl.text(32, CapMid{252}, Align::Left, TextStyleId::Caption, p.text2, "FREEZING TRACK");
            freezeWave_.draw(dl, p, ctx.nowMs, state().reduceMotion, {182, 240, 92, 24});
        }
    }

    // The name row: the name in title (text-3 without a sample, "----" with neither), with a name of its own the
    // sample's name after it in body text-3, the pencil at the right end (text-2, accent while focused) and the ring.
    void nameRow(DrawList& dl, const UiContext& ctx, const TrackSummary& s) const
    {
        const auto& p = ctx.palette;
        const bool focused = focus_ == kNameItem;
        constexpr float kPencil = 24, kGap = 12;
        const auto panel = namePanel();
        const float left = p.cloudPop ? panel.x + 14 : 32;
        const float kPencilX = p.cloudPop ? panel.right() - 34 : hasLowChip() ? kNameRowShort.right() - 32 : 540;
        if (p.cloudPop)
            draw::panelFace(dl, p, panel, p.surface2, 14, focused);
        const float room = kPencilX - kGap - left; // the name and the sample's name end before the pencil
        const auto measure = [&ctx](TextStyleId st, std::string_view x)
        { return ctx.measure ? ctx.measure(st, x) : 9.0f * static_cast<float>(x.size()); };
        if (s.name.empty())
            dl.text(left, 224, Align::Left, TextStyleId::Title, p.text3, "----");
        else
        {
            TrackTile::drawName(dl, ctx, left, 224, room, TextStyleId::Title,
                                s.missing || ! s.hasContent ? p.text3 : p.text1, s.name);
            const float after = left + measure(TextStyleId::Title, s.name) + kGap;
            if (! s.ownName.empty() && ! s.sampleName.empty() && room - (after - left) > 48)
            {
                char sbuf[96];
                const auto sample = TrackTile::middleTruncate(s.sampleName, room - (after - left), TextStyleId::Body,
                                                              ctx.measure, sbuf, sizeof sbuf);
                dl.text(after, 224, Align::Left, TextStyleId::Body, p.text3, sample);
            }
        }
        glyph::draw(dl, glyph::Kind::Edit, kPencilX, 224 - kPencil / 2, kPencil, focused ? p.accent : p.text2);
        if (focused)
            draw::focusRing(dl, p, p.cloudPop ? panel : (hasLowChip() ? kNameRowShort : kNameRow),
                            p.cloudPop ? 14 : tk::radiusS);
    }

    // A small key of the header: what it is and its value, in text-1 as it comes and in accent when it is `changed`; the
    // value alone (centred) when both do not fit it in Caption. The focus ring while the rotary is on it.
    void headerChip(DrawList& dl, const UiContext& ctx, const RectF& r, int item, std::string_view label,
                    std::string_view value, bool changed) const
    {
        const auto& p = ctx.palette;
        const bool focused = focus_ == item;
        if (p.cloudPop)
            draw::panelFace(dl, p, r, p.surface2, 12, focused);
        else
            dl.fill(r, p.surface2, tk::radiusS);
        if (p.driftos && focused)
            theme::drawSelectionInk(dl, r, p.bg);
        if (changed)
            dl.stroke(r, p.accent, 1, p.cloudPop ? 12 : tk::radiusS);
        const float cy = r.y + r.h / 2;
        const auto w = [&ctx](std::string_view s) { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 0.0f; };
        const auto ink = changed ? p.accent : p.text1;
        if (w(label) + w(value) + 20 <= r.w)
        {
            dl.text(r.x + 8, CapMid{cy}, Align::Left, TextStyleId::Caption, p.text3, label);
            dl.text(r.x + r.w - 8, CapMid{cy}, Align::Right, TextStyleId::Caption, ink, value);
        }
        else
            dl.text(r.x + r.w / 2, CapMid{cy}, Align::Centre, TextStyleId::Caption, ink, value);
        if (focused)
            draw::focusRing(dl, p, r, p.cloudPop ? 12 : tk::radiusS);
    }

    // MUTE MODE: SOUND (default) or STEPS (the accent is the MIXER's MUTE colour).
    void muteModeButton(DrawList& dl, const UiContext& ctx, int t) const
    {
        const bool steps = trackFlag(*host_, "track.muteMode", t);
        headerChip(dl, ctx, kMuteMode, kMuteItem, "MUTE", steps ? "STEPS" : "SOUND", steps);
    }

    // DECK: whether DriftOS's STOP stops the song too.
    bool followsStop(int t) const noexcept { return trackFlag(*host_, kDeckFollowStopKey, t, true); }

    // AUDIO IN (EXTERNAL MIDI): the unit's INPUT 1-2 played through the track; an input in accent (it sounds).
    static constexpr int kAudioInMax = 3; // params catalogue track.synthInput (model/InputCodes.h kSynthInputMax)
    int audioIn(int t) const noexcept
    {
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, "track.synthInput", t))), 0, kAudioInMax);
    }
    void audioInButton(DrawList& dl, const UiContext& ctx, int t) const
    {
        static constexpr std::string_view kChoices[] = {"OFF", "IN 1-2", "IN 1", "IN 2"};
        const int mode = audioIn(t);
        headerChip(dl, ctx, kLowChip, kAudioInItem, "AUDIO", kChoices[static_cast<std::size_t>(mode)], mode != 0);
    }

    void action(DrawList& dl, const UiContext& ctx, int slot, const Action& a, bool focused) const
    {
        const auto& p = ctx.palette;
        const auto r = actionRect(slot);
        switch (a.kind)
        {
        case AK::None:
            return;
        case AK::Button:
        {
            const auto* v = a.runs.id.empty() ? nullptr : deck();
            const bool off = frozenHeld(slot) || (! a.runs.id.empty() && (v == nullptr || ! v->ready()));
            const bool playing = a.runs.id == kDeckPlay && v != nullptr && v->playing && ! v->cueing;
            const bool lit = ! off && ((a.runs.id == kDeckCue && v->cueing) || (a.runs.id == kDeckSyncKey && v->sync));
            Button::draw(dl, ctx, r, {playing ? "PAUSE" : a.label, lit ? ButtonStyle::Primary : ButtonStyle::Plain, off,
                                      false, focused});
            if (focused && ! p.driftos)
                ModuleCard::focusCorner(dl, p, r);
            return;
        }
        case AK::Value:
            draw::panelFace(dl, p, r, p.surface2, tk::radiusM, focused);
            if (a.binds == "track.input")
                sourceValue(dl, ctx, r);
            else
            {
                dl.text(r.x + 80, 184, Align::Centre, TextStyleId::Caption, p.text2, a.label);
                dl.fill({r.x + 12, 198, 136, 32}, p.surface1, tk::radiusS);
                dl.text(r.x + 80, CapMid{214}, Align::Centre, TextStyleId::ValueS, p.text1, valueOf(slot, a));
            }
            if (focused)
            {
                draw::focusRing(dl, p, r, tk::radiusM);
                if (! a.opens.empty() && a.binds == "track.input")
                    ModuleCard::focusCorner(dl, p, r); // push opens the THRU SOURCE popup
            }
            return;
        case AK::Toggle:
        {
            const bool on = trackFlag(*host_, a.binds, state().selectedTrack);
            if (a.binds == "track.motionRec") // MOTION RECORD: the label raised, ENABLED (rec) / DISABLED under it
            {
                Toggle::draw(dl, ctx, r, {{}, on, false, false, focused, p.rec}, Toggle::Lamp::FullWidth);
                dl.text(r.x + r.w / 2, r.y + 34, Align::Centre, controlLabelStyle(ctx, a.label, r.w),
                        p.text1, a.label);
                dl.text(r.x + r.w / 2, r.y + 56, Align::Centre, TextStyleId::Caption, on ? p.rec : p.text3,
                        on ? "ENABLED" : "DISABLED");
                return;
            }
            Toggle::draw(dl, ctx, r, {a.label, on, false, false, focused, p.warn}, Toggle::Lamp::FullWidth);
            return;
        }
        }
    }

    // THRU SOURCE: "SOURCE" and the side (INT / USB tag), then the device (LINE IN, the USB interface's name) over the
    // channel ("L/R STEREO", "IN 3 MONO"). A source the running devices lack: /!\ and the channel in warn.
    void sourceValue(DrawList& dl, const UiContext& ctx, RectF r) const
    {
        const auto& p = ctx.palette;
        const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", state().selectedTrack)));
        const auto* view = host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
        const bool usb = popups::sourceDevice(code) == popups::SourceDevice::External;
        const bool present = popups::sourcePresent(view, code);
        dl.text(r.x + 12, 181, Align::Left, TextStyleId::Caption, p.text2, "SOURCE");
        const std::string_view tag = usb ? "USB" : "INT";
        const float tw = (ctx.measure ? ctx.measure(TextStyleId::Caption, tag) : 24.0f) + 12;
        dl.fill({r.right() - 12 - tw, 173, tw, 16}, usb ? p.accentWeak : p.surface3, tk::radiusXs);
        dl.text(r.right() - 12 - tw / 2, CapMid{181}, Align::Centre, TextStyleId::Caption, usb ? p.accent : p.text2,
                tag);
        const RectF box {r.x + 12, 192, 136, 42};
        dl.fill(box, p.surface1, tk::radiusS);
        std::string_view device = "LINE IN";
        if (usb)
            device = view != nullptr && ! view->interfaceName.empty() ? std::string_view(view->interfaceName)
                                                                      : std::string_view("USB INTERFACE");
        char name[48], channel[24];
        const float inset = present ? 8.0f : 26.0f;
        dl.text(box.x + inset, 203, Align::Left, TextStyleId::Caption, p.text3,
                TrackTile::middleTruncate(device, box.w - inset - 8, TextStyleId::Caption, ctx.measure, name,
                                          sizeof name));
        dl.text(box.x + inset, 222, Align::Left, TextStyleId::BodyStrong, present ? p.text1 : p.warn,
                popups::sourceChannel(code, channel, sizeof channel));
        if (! present)
            glyph::draw(dl, glyph::Kind::Caution, box.x + 6, 205, tk::sizeIconS, p.warn);
    }

    // BANK SELECT (`M000 L000`) and PROG CHANGE (`000`) of a MIDI track from the midi.* values (UI-293/294; `---` =
    // OFF, not sent); an AS-1 track's as its pickers name them (`U1`, `P01`); the action's own text while those are
    // not known.
    std::string_view valueOf(int slot, const Action& a) const
    {
        const bool as1 = a.opens == "as1.bankSelect" || a.opens == "as1.progChange";
        if (host_->values().spec("midi.bankMsb") == nullptr ||
            (! as1 && a.opens != "midi.bankSelect" && a.opens != "midi.progChange"))
            return a.value;
        const int t = state().selectedTrack;
        auto stored = [&](std::string_view key)
        { return static_cast<int>(std::lround(trackParam(*host_, key, t, -1))); };
        auto& out = values_[static_cast<std::size_t>(slot & 3)];
        if (a.opens == "as1.bankSelect")
        {
            const int msb = stored("midi.bankMsb"), lsb = stored("midi.bankLsb");
            return msb == 0 && lsb >= 0 && lsb < static_cast<int>(std::size(kAs1Banks))
                       ? kAs1Banks[static_cast<std::size_t>(lsb)]
                       : std::string_view("---");
        }
        if (a.opens == "as1.progChange")
        {
            const int pc = stored("midi.program");
            if (pc < 0 || pc >= kAs1Programs)
                out.set("---");
            else
                out.format("P%02d", pc + 1);
            return out.view();
        }
        auto three = [](char* o, int v) { v < 0 ? std::snprintf(o, 4, "---") : std::snprintf(o, 4, "%03d", v & 127); };
        char m[4], l[4], pg[4];
        three(m, stored("midi.bankMsb"));
        three(l, stored("midi.bankLsb"));
        three(pg, stored("midi.program"));
        if (a.opens == "midi.bankSelect")
            out.format("M%s L%s", m, l);
        else
            out.set(pg);
        return out.view();
    }

    // A held step's chance on knob 6: its PROBABILITY and, above 100 %, its CONDITION.
    static constexpr int kChanceColumn = base::kKnobs - 1;
    static constexpr std::string_view kProbability = "seq.probability", kCondition = "seq.condition";
    struct Chance
    {
        int percent = 100, condition = 0; // 0 = ALWAYS
        // The knob's position: 0–100 %, then the conditions in their order.
        int position() const noexcept { return percent < 100 ? percent : 100 + condition; }
    };
    bool chanceHeld() const
    {
        return host_ != nullptr && state().stepHeld > 0 && ! state().shift && chain().sequence &&
               ! frozenHeld(kSeqItem);
    }
    int lastCondition() const
    {
        const auto* spec = host_->values().spec(kCondition);
        return spec != nullptr ? static_cast<int>(std::lround(spec->maxValue)) : 0;
    }
    Chance chanceOf(int step) const // step 0: the track's own
    {
        const auto scope = state().trackScope();
        const auto value = [&](std::string_view key) {
            float v = 0;
            if (step <= 0 || ! host_->values().lockOf(key, scope, step, v))
                v = host_->values().get(key, scope);
            return static_cast<int>(std::lround(v));
        };
        return {std::clamp(value(kProbability), 0, 100), std::clamp(value(kCondition), 0, lastCondition())};
    }
    template <std::size_t N> void chanceText(Chance c, FixedText<N>& text) const
    {
        char condition[8]{}; // lint-ok: text size. "!1ST", "8:8"
        if (const auto* spec = host_->values().spec(kCondition); spec != nullptr && c.condition > 0)
            spec->formatValue(static_cast<float>(c.condition), condition, sizeof condition);
        if (condition[0] == 0)
            text.format("%d%%", c.percent);
        else if (c.percent == 100)
            text.set(condition);
        else
            text.format("%d%% %s", c.percent, condition);
    }
    void turnChance(int detents)
    {
        const auto steps = state().heldPatternSteps();
        std::array<ParamSource::LockEdit, 2 * base::kStepsPerPattern> edits {};
        std::size_t count = 0;
        const int last = 100 + lastCondition();
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            if (! steps[static_cast<std::size_t>(s)])
                continue;
            const int before = chanceOf(s + 1).position();
            const int after = std::clamp(before + detents, 0, last);
            if (after == before)
                continue;
            edits[count++] = {kProbability, s + 1, static_cast<float>(std::min(after, 100))};
            if (before > 100 || after > 100)
                edits[count++] = {kCondition, s + 1, static_cast<float>(std::max(after - 100, 0))};
        }
        if (count > 0)
            host_->values().setLocks(state().trackScope(), {edits.data(), count}, state().stepGesture);
    }

    void sequence(DrawList& dl, const UiContext& ctx, bool present) const
    {
        const auto& p = ctx.palette;
        const auto r = sequenceRect();
        if (! present)
        {
            ModuleCard::emptyPlace(dl, ctx, kSequenceRow, tk::radiusM);
            return;
        }
        const bool held = frozenHeld(kSeqItem); // disabled: the print holds the notes
        draw::panelFace(dl, p, r, held ? p.surface1 : p.surface2, tk::radiusM, focus_ == kSeqItem);
        const float titleY = r.y + (p.cloudPop ? 15 + capMidAboveCentre(TextStyleId::Label) : 14);
        dl.text(r.x + r.w / 2, titleY, Align::Centre, TextStyleId::Label, held ? p.text3 : p.text1, "SEQUENCE");
        if (! held) // the held step's chance, else the track's (knob 6)
        {
            FixedText<16> chance; // lint-ok: text size. "100% !1ST"
            chanceText(chanceOf(state().heldPatternStep()), chance);
            FixedText<24> prob;
            prob.format("PROB %.*s", static_cast<int>(chance.view().size()), chance.view().data());
            dl.text(r.x + (p.cloudPop ? 22 : 16), CapMid {r.y + (p.cloudPop ? 15 : 14)}, Align::Left, TextStyleId::Caption, p.text2, prob.view());
        }
        dl.fill({r.x + 16, r.y + 26, r.w - 32, 54},
                p.cloudPop ? theme::withOpacity(p.surface1, 0.74f) : p.surface1, p.cloudPop ? 12 : tk::radiusS);
        const float ix = r.x + 32, iw = r.w - 64;
        static constexpr std::string_view steps[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                                     "9", "10", "11", "12", "13", "14", "15", "16"};
        constexpr int kSteps = static_cast<int>(std::size(steps));
        for (int i = 0; i < kSteps; ++i)
            dl.text(ix + iw * (static_cast<float>(i) + 0.5f) / kSteps, r.y + 40, Align::Centre, TextStyleId::Caption,
                    held ? p.text3 : p.text2, steps[i]);
        constexpr int kTicks = kSteps * 6; // six ticks per step, the step boundaries tall
        for (int k = 0; k <= kTicks; ++k)
        {
            const bool tall = k % 6 == 0;
            draw::vline(dl, ix + iw * static_cast<float>(k) / kTicks, r.y + (tall ? 56 : 62), r.y + 72,
                        tall && ! held ? p.borderStrong : p.border);
        }
        // The triggers of the shown bar come from the pattern; none are drawn here. MOTION RECORD's recorded movement
        // (ported from tristantinus's SP-16 APP, its own design): a 2 lpx accent line under each step of the shown bar
        // that holds a point of an ON lane.
        if (const auto* mv = host_->viewAs<MotionView>("motion"); mv != nullptr && mv->recordedSteps.any())
        {
            const int bar = state().bars.shown();
            for (int i = 0; i < kSteps; ++i)
                if (mv->recordedSteps[bar * kSteps + i])
                    dl.fill({ix + iw * static_cast<float>(i) / kSteps + 2, r.y + 75, iw / kSteps - 4, 2}, p.accent);
        }
        if (focus_ == kSeqItem)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::focusCorner(dl, p, r);
        }
    }

    // The way into GENERATE: whether the track generates its hits, and from which rhythm.
    void generate(DrawList& dl, const UiContext& ctx, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = generateRect();
        const bool held = frozenHeld(kGenerateItem);
        const auto* v = host_->viewAs<SequenceView>("sequence");
        const bool on = ! held && v != nullptr && (v->generative || v->genFrozen);
        draw::panelFace(dl, p, r, held ? p.surface1 : p.surface2, tk::radiusM, focus_ == kGenerateItem);
        const float mid = r.x + r.w / 2;
        const float titleY = r.y + (p.cloudPop ? 15 + capMidAboveCentre(TextStyleId::Label) : 14);
        dl.text(mid, titleY, Align::Centre, TextStyleId::Label, held ? p.text3 : p.text1, "GENERATE");
        const RectF well{r.x + 12, r.y + 26, r.w - 24, 54};
        dl.fill(well, p.cloudPop ? theme::withOpacity(p.surface1, 0.74f) : p.surface1, p.cloudPop ? 12 : tk::radiusS);
        const std::string_view rhythm = ! on ? "" : v->genFrozen ? "FROZEN" : v->genCell;
        const float line = on ? well.y + 17 : well.y + well.h / 2;
        draw::toggleLamp(dl, p, {mid - 28, line - 6, 22, 12}, on, colour, held);
        dl.text(mid + 4, CapMid{line}, Align::Left, TextStyleId::Label,
                on     ? p.text1
                : held ? p.text3
                       : p.text2,
                on ? "ON" : "OFF");
        if (on)
            dl.text(mid, CapMid{well.y + 39}, Align::Centre, TextStyleId::Caption, p.text2, rhythm);
        if (focus_ == kGenerateItem)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::focusCorner(dl, p, r);
        }
    }

    // AUTOMATION bar: the parameters and steps holding motion in the current pattern, one tick per step that holds some
    // (the pattern's length across the bar), MOTION RECORD's state; a tap opens the AUTOMATION page.
    mutable int drawnMode_ = 0;
    RectF motionRect() const noexcept
    {
        return mode_ == kPluginMode ? kPluginMotion : mode_ == kExternalMidi ? kPartMotion : kMotion;
    }

    void routeTile(DrawList& dl, const UiContext& ctx, int item, RectF r, std::string_view key,
                   std::string_view title, std::string_view display = {}) const
    {
        const auto& p = ctx.palette;
        char label[40];
        const auto value = key.empty() ? display : host_->values().label(key, state().trackScope(), label, sizeof label);
        draw::panelFace(dl, p, r, p.surface2, tk::radiusM, focus_ == item);
        dl.text(r.x + 14, r.y + 18, Align::Left, TextStyleId::Caption, p.text2, title);
        dl.text(r.x + 14, r.y + 44, Align::Left, TextStyleId::BodyStrong, value == "OFF" ? p.text3 : item == kModeItem ? p.rec : p.text1, value);
        dl.text(r.right() - 16, CapMid{r.y + r.h / 2}, Align::Centre, TextStyleId::Title, p.text2, "›");
        if (focus_ == item)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void motionBar(DrawList& dl, const UiContext& ctx, bool present, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = motionRect();
        if (! present)
        {
            ModuleCard::emptyPlace(dl, ctx, r, tk::radiusM);
            return;
        }
        draw::panelFace(dl, p, r, p.surface2, tk::radiusM, focus_ == kMotionItem);
        const float cy = r.y + r.h / 2;
        dl.text(r.x + 24, CapMid{cy}, Align::Left, TextStyleId::Label, p.text1, "AUTOMATION");
        const float labelW =
            ctx.measure ? ctx.measure(TextStyleId::Label, "AUTOMATION") : 104.0f; // the caption starts past it
        const auto* mv = host_->viewAs<MotionView>("motion");
        const int length = mv != nullptr ? std::clamp(mv->length, 1, base::kStepsPerPattern) : MotionView {}.length;
        const int params = mv != nullptr ? std::popcount(mv->lanes) + std::popcount(mv->lanesHi) + mv->recordedLanes + mv->pluginLanes : 0;
        const base::StepMask stepMask = mv != nullptr ? (mv->stepsMask | mv->recordedSteps) : base::StepMask{};
        const auto steps = static_cast<int>(stepMask.count());
        if (params == 0)
            motionText_.set("NO AUTOMATION");
        else if (steps == 0)
            motionText_.format("%d PARAM%s", params, params == 1 ? "" : "S");
        else
            motionText_.format("%d PARAM%s \xC2\xB7 %d STEP%s", params, params == 1 ? "" : "S", steps,
                               steps == 1 ? "" : "S");
        dl.text(r.x + 36 + labelW, CapMid{cy}, Align::Left, TextStyleId::Caption, params == 0 ? p.text3 : p.text2,
                motionText_.view());
        // The steps holding motion, across the pattern.
        const float x0 = r.x + 360, w = r.w - 360 - 200;
        dl.fill({x0, cy - 1, w, 2}, p.border);
        for (int s = 0; s < length; ++s)
        {
            if (! stepMask[s])
                continue;
            const float sx = x0 + w * static_cast<float>(s) / static_cast<float>(length);
            dl.fill({sx, cy - 10, std::max(2.0f, w / static_cast<float>(length) - 2), 20}, colour, 2);
        }
        const bool rec = trackFlag(*host_, "track.motionRec", state().selectedTrack);
        dl.fill({r.right() - 176, cy - 4, 8, 8}, rec ? p.rec : p.borderStrong, 4);
        dl.text(r.right() - 160, CapMid{cy}, Align::Left, TextStyleId::Caption, rec ? p.rec : p.text3,
                rec ? "REC ENABLED" : "REC DISABLED");
        dl.text(r.right() - 24, cy, Align::Right, TextStyleId::Label, p.text2, "\xE2\x80\xBA"); // ›
        if (focus_ == kMotionItem)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::focusCorner(dl, p, r);
        }
    }

    // --- ANIMATED FX ICONS (UTILITY › DISPLAY; FxIconMotion.h) ------------------------------------------------------
    // The FX cards' icons move only with the setting on, while the transport plays or within half a second of the
    // track sounding; a bypassed or empty slot stays still. The poses step every 50 ms (≤ 20 a second, so the frame
    // diff redraws the icons no more often) and each slot's phase advances by its effect's rate over the step (at most
    // 0.1 s, after a stall), so a rate change never jumps. Off, or with the TRACK MENU closed, nothing runs.
    static constexpr double kFxStepMs = 50, kFxSoundingMs = 500, kFxMaxStepS = 0.1;
    // A track's last trigger: a pad press (the shell's) or a step or MIDI note (the engine's feed), as HOME flashes.
    double fxLastHitMs(int track1Based) const noexcept
    {
        const auto& s = host_->state().tracks[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
        return std::max(s.lastHitMs, host_->feeds().lastHitMs(track1Based));
    }
    bool fxSounding(double nowMs) const noexcept
    {
        const auto& st = host_->state();
        return st.playing || nowMs - fxLastHitMs(st.selectedTrack) < kFxSoundingMs;
    }
    bool fxAnyLive() const noexcept
    {
        const auto* slots = rackView();
        for (int u = 0; u < base::kInsertsPerTrack; ++u)
            if (const auto& v = fxSlotOf(slots, base::insertFxSlot(u)); ! fxIsNone(v.effect) && ! v.bypass)
                return true;
        return false;
    }
    void fxFrame(double nowMs) const
    {
        fxAnimOn_ = host_->values().get("ui.fxIconAnim", 0) >= 0.5f;
        fxMoving_ = fxAnimOn_ && fxSounding(nowMs);
        if (! fxMoving_)
        {
            fxStep_ = -1;
            return;
        }
        const double step = std::floor(nowMs / kFxStepMs);
        if (step == fxStep_)
            return; // the poses of this step
        const double dt = fxStep_ < 0 ? 0 : std::min(kFxMaxStepS, (nowMs - fxStepMs_) / 1000);
        fxStep_ = step;
        fxStepMs_ = nowMs;
        const auto* slots = rackView();
        for (int u = 0; u < base::kInsertsPerTrack; ++u)
        {
            const auto i = static_cast<std::size_t>(u);
            const auto& v = fxSlotOf(slots, base::insertFxSlot(u));
            fxLive_[i] = ! fxIsNone(v.effect) && ! v.bypass;
            if (! fxLive_[i])
                continue;
            const auto drive = fxDrive(v, nowMs);
            // 12 whole cycles of every motion (the delay's sequence is 3), so the wrap is seamless
            fxPhase_[i] = std::fmod(fxPhase_[i] + static_cast<double>(drive.hz) * dt, 12.0);
            fxPose_[i] = fxIconMotion(iconIdFor(v.icon.empty() ? v.effect : v.icon), drive, fxPhase_[i], nowMs);
        }
    }
    const IconMotion* fxPose(FxSlot slot) const noexcept
    {
        const auto i = static_cast<std::size_t>(base::insertFxUnit(slot));
        return fxMoving_ && fxLive_[i] ? &fxPose_[i] : nullptr;
    }
    // A slot's drive: its page's visual model from the knob values (as the FX page reads them), the track's level and
    // its last hit (the ducker's: its SOURCE track's).
    FxIconDrive fxDrive(const FxSlotView& v, double nowMs) const
    {
        const auto& st = host_->state();
        auto& values = host_->values();
        const auto scope = st.trackScope();
        auto knob = [&](std::string_view key)
        {
            const auto* spec = key.empty() ? nullptr : values.spec(key);
            return spec == nullptr ? 0.0f : spec->normalised(values.get(key, scope));
        };
        if (v.effect == "dynamiceq") // icon brightness follows the track level alone
        {
            FxIconDrive d{};
            d.level = std::clamp((st.selected().levelDb + 60) / 60, 0.0f, 1.0f);
            return d;
        }
        fxvis::VisualInputs in;
        for (std::size_t n = 0; n < v.columns.size(); ++n)
        {
            in.knob01[n] = knob(v.columns[n]);
            in.knob01[n + base::kKnobs] = knob(v.shiftColumns[n]);
        }
        for (std::size_t n = 0; n < in.options.size() && n < v.options.size(); ++n)
            if (const auto* spec = v.options[n].key.empty() ? nullptr : values.spec(v.options[n].key))
                in.options[n] = static_cast<int>(std::lround(values.get(v.options[n].key, scope) - spec->minValue));
        in.sync = v.sync;
        in.bpm = std::strtod(st.bpm.text, nullptr);
        if (in.bpm <= 0)
            in.bpm = 120;
        fxvis::VisualModel model;
        fxvis::visualAdapter(v.visual, v.effect)(in, model);
        model.sync = in.sync;
        auto d = fxIconDrive(v.visual, model, in.bpm);
        d.level = std::clamp((st.selected().levelDb + 60) / 60, 0.0f, 1.0f);
        const int source = v.visual == "duckEnvelope" && in.options[1] >= 0 ? in.options[1] : st.selectedTrack - 1;
        d.sinceHitMs = nowMs - fxLastHitMs((source & (base::kTracks - 1)) + 1); // TRANSIENT, DUCKER: steps too
        return d;
    }
    bool fxDirty(double nowMs) const noexcept
    {
        if (! fxAnimOn_)
            return false;
        if (! fxSounding(nowMs))
            return fxMoving_; // once more, to draw the icons still
        return std::floor(nowMs / kFxStepMs) != fxStep_ && fxAnyLive();
    }
    mutable bool fxAnimOn_ = false, fxMoving_ = false;
    mutable double fxStep_ = -1, fxStepMs_ = 0;
    mutable std::array<bool, base::kInsertsPerTrack> fxLive_ {};
    mutable std::array<double, base::kInsertsPerTrack> fxPhase_ {};
    mutable std::array<IconMotion, base::kInsertsPerTrack> fxPose_ {};

    ScreenHost* host_;
    PluginKnobs knobs_;
    LoadingWave sampleWave_ {52, 24}, freezeWave_ {52, 24};
    mutable PluginFreezeState drawnFreeze_ = PluginFreezeState::Empty;
    MidiFxKnobs midiFxKnobs_;
    MidiCcStrip ccStrip_;
    DeckKnobs deckKnobs_;
    mutable DeckDisplay deckDisplay_;
    DeckPadCard deckPad_;
    bool cueHeld_ = false, focusedDown_ = false; // CUE is pressed; the finger went down on the selected song
    mutable const SynthCcNames* ccNames_ = nullptr;
    mutable bool as1_ = false, audio_ = false;
    mutable int mode_ = 0, focus_ = 2, boundFocus_ = -2;
    mutable const StripSpec* boundPlugin_ = nullptr;
    mutable const StripSpec* boundMidiFx_ = nullptr;
    mutable const StripSpec* boundDevice_ = nullptr;
    mutable int rackCursor_ = 0; // the DEVICE CHAIN place the rotary is on, while the chain holds the focus
    mutable std::array<StripSpec, 2> deviceStrips_ {};
    mutable std::array<FixedText<64>, 2> deviceTabs_ {}, deviceShiftTabs_ {}; // lint-ok: text size. Device strip tabs
    mutable int deviceStripIndex_ = 0;
    mutable std::uint32_t drawnMidiFx_ = 0;
    mutable std::array<std::array<char, 40>, kMidiFxSlots> midiFxSummary_ {};
    mutable const StripSpec* boundStrip_ = nullptr;
    mutable std::array<StripSpec, 2> heldStrips_ {}; // boundStrip_ with the held step's chance on knob 6
    mutable const StripSpec* heldSource_ = nullptr;
    mutable std::size_t heldIndex_ = 0;
    mutable FixedText<16> chanceText_ {}; // lint-ok: text size. "100% !1ST"
    mutable std::uint64_t pluginChanges_ = 0;
    mutable std::array<char, 96> pluginTitle_ {};
    mutable MidiMeter drawnMidi_ {};
    mutable std::array<int, 2> drawnMixerLevel_ {-120, -120};
    mutable SampleView view_ {};
    mutable std::array<FixedText<16>, 4> values_ {}; // lint-ok: text size. BANK SELECT / PROG CHANGE texts
    mutable std::array<FixedText<12>, 3> mixLabels_ {};
    mutable FixedText<40> motionText_ {};
};

std::unique_ptr<Widget> makeTrackPanel(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<TrackPanel>(a);
}
} // namespace

void registerTrackMenu(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ModuleCard", &makeTrackPanel);
    screens.add(ScreenSpec {.id = "track.menu",
                            .title = "TRACK MENU",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackTypeBypass,
                            .rail = {},
                            .bodyComponent = "ModuleCard",
                            .strip = {"TRACK MENU", {}}});
}
} // namespace gui::screens
