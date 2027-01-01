// The screen catalogue (plan §12.2): every screen registers its descriptor and body factory here, explicitly (v1 used
// static registrars; v2 forbids them). registerAll fills both registries with every screen of the application;
// registerPopups fills the popup registry with every popup a feature registers (ids ScreenHost::open presents).
#pragma once

#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"

namespace gui::screens
{
void registerHome(ScreenRegistry&, BodyRegistry&);
void registerTrackMenu(ScreenRegistry&, BodyRegistry&);
void registerDeck(ScreenRegistry&, BodyRegistry&); // DECK, a DECK track's full page (trackmenu/DeckScreen.cpp)
void registerPlayback(ScreenRegistry&, BodyRegistry&);
void registerLfo(ScreenRegistry&, BodyRegistry&);
void registerMidiFx(ScreenRegistry&, BodyRegistry&); // MIDI FX (gui/screens/midifx)
void registerSequence(ScreenRegistry&, BodyRegistry&);
void registerGenerate(ScreenRegistry&, BodyRegistry&);
void registerMotion(ScreenRegistry&, BodyRegistry&);
void registerChords(ScreenRegistry&, BodyRegistry&);
void registerMidiTrack(ScreenRegistry&, BodyRegistry&);
void registerEffects(ScreenRegistry&, BodyRegistry&);
void registerTrackSetting(ScreenRegistry&, BodyRegistry&);
void registerBrowse(ScreenRegistry&, BodyRegistry&);
void registerAmpEnvelope(ScreenRegistry&, BodyRegistry&);
void registerSetScale(ScreenRegistry&, BodyRegistry&);
void registerSetSlice(ScreenRegistry&, BodyRegistry&);
void registerSamplingEdit(ScreenRegistry&, BodyRegistry&);
void registerLiveSampling(ScreenRegistry&, BodyRegistry&);
void registerUtility(ScreenRegistry&, BodyRegistry&);      // UTILITY and its list pages (utility/SettingsList.cpp)
void registerSongData(ScreenRegistry&, BodyRegistry&);     // SONG DATA, what is kept of the decks' songs (utility/)
void registerControllers(ScreenRegistry&, BodyRegistry&);  // CONTROLLERS, KEYBOARD MAP (controllers/)
void registerTouchStrip(ScreenRegistry&, BodyRegistry&);   // TOUCH STRIP SETTING (USER1 / USER2) (touchstrip/)
void registerTouchCalibration(ScreenRegistry&, BodyRegistry&); // TOUCH PANEL CALIBRATION (touchcal/)
void registerBpmQuantize(ScreenRegistry&, BodyRegistry&); // the BPM/QUANTIZE panel body
void registerBpmQuantizePopup(PopupRegistry&);            // … and its Modal popup `bpmQuantize`
void registerMixer(ScreenRegistry&, BodyRegistry&);
void registerCue(ScreenRegistry&, BodyRegistry&);
void registerXyFx(ScreenRegistry&, BodyRegistry&); // XY FX (freesp16, xyfx/)
void registerXfader(ScreenRegistry&, BodyRegistry&); // XFADER (freesp16, xfader/)
void registerOutput(ScreenRegistry&, BodyRegistry&);
void registerAfs(ScreenRegistry&, BodyRegistry&);
void registerMasterMeter(ScreenRegistry&, BodyRegistry&); // MASTER METER (mixer/MasterMeterScreen.cpp)
void registerStereoImage(ScreenRegistry&, BodyRegistry&); // its STEREO IMAGE page (mixer/StereoImageScreen.cpp)
void registerOscilloscope(ScreenRegistry&, BodyRegistry&); // … and OSCILLOSCOPE (mixer/OscilloscopeScreen.cpp)
void registerMeterAnalysis(ScreenRegistry&, BodyRegistry&); // TUNER and SPECTRUM
void registerArranger(ScreenRegistry&, BodyRegistry&);
void registerProject(ScreenRegistry&, BodyRegistry&);
void registerRender(ScreenRegistry&, BodyRegistry&);
void registerSceneManager(ScreenRegistry&, BodyRegistry&);
void registerHistory(ScreenRegistry&, BodyRegistry&); // UNDO / REDO, SHIFT + the UTILITY key (history/)
void registerPluginPage(ScreenRegistry&, BodyRegistry&); // PLUGIN (a PLUGIN track's OPEN UI, plugin/)

void registerAll(ScreenRegistry&, BodyRegistry&);
void registerPopups(PopupRegistry&);
} // namespace gui::screens
