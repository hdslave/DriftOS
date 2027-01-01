#include "gui/screens/Screens.h"

#include "gui/popups/Popups.h"
#include "gui/screens/plugin/PluginPresets.h"

namespace gui::screens
{
void registerAll(ScreenRegistry& screens, BodyRegistry& bodies)
{
    registerHome(screens, bodies);
    registerTrackMenu(screens, bodies);
    registerDeck(screens, bodies);
    registerPlayback(screens, bodies);
    registerLfo(screens, bodies);
    registerSequence(screens, bodies);
    registerGenerate(screens, bodies);
    registerMotion(screens, bodies);
    registerChords(screens, bodies);
    registerMidiTrack(screens, bodies);
    registerEffects(screens, bodies);
    registerTrackSetting(screens, bodies);
    registerBrowse(screens, bodies);
    registerAmpEnvelope(screens, bodies);
    registerSetScale(screens, bodies);
    registerSetSlice(screens, bodies);
    registerSamplingEdit(screens, bodies);
    registerLiveSampling(screens, bodies);
    registerUtility(screens, bodies);
    registerSongData(screens, bodies);
    registerControllers(screens, bodies);
    registerTouchStrip(screens, bodies);
    registerTouchCalibration(screens, bodies);
    registerBpmQuantize(screens, bodies);
    registerMixer(screens, bodies);
    registerCue(screens, bodies);
    registerXyFx(screens, bodies);
    registerXfader(screens, bodies);
    registerOutput(screens, bodies);
    registerAfs(screens, bodies);
    registerMasterMeter(screens, bodies);
    registerStereoImage(screens, bodies);
    registerOscilloscope(screens, bodies);
    registerMeterAnalysis(screens, bodies);
    registerArranger(screens, bodies);
    registerProject(screens, bodies);
    registerRender(screens, bodies);
    registerSceneManager(screens, bodies);
    registerHistory(screens, bodies);
    registerPluginPage(screens, bodies);
    registerMidiFx(screens, bodies);
}

void registerPopups(PopupRegistry& popups)
{
    registerBpmQuantizePopup(popups);
    popups::registerTrackPopups(popups);
    popups::registerPluginSelect(popups);
    popups::registerFxSelect(popups);
    popups::registerPitchRange(popups);
    popups::registerSourcePopup(popups);
    popups::registerTrackScreenPopups(popups);
    popups::registerSlicePopups(popups);
    popups::registerUtilityPopups(popups);
    registerPluginPresets(popups);
}
} // namespace gui::screens
