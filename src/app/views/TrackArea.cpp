// The Track area's views and commands (app/views/Areas.h): TRACK MENU, PLAYBACK, SLICE / SET SCALE, AMP ENVELOPE,
// LFO, SEQUENCE, MOTION, MIDI NOTE / CC, FX1 / FX2 (and the bus FX panel's slots), TRACK SETTING, BROWSE, SAMPLING /
// LIVE SAMPLING and the track popups. Each part lives in app/views/track/<Part>.cpp and shares one track::Shared.
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/track/TrackShared.h"

#include <memory>

namespace app
{
void registerTrackArea(UiRouter& router, AppContext& context)
{
    // The router's handlers keep the shared state alive (they live as long as the router).
    auto shared = std::make_shared<track::Shared>(context);
    router.addFrame([shared](double) {}); // owner of last resort: frames live as long as the router
    track::registerChords(router, *shared);
    track::registerSequence(router, *shared);
    track::registerEffects(router, *shared);
    track::registerBrowse(router, *shared);
    track::registerMotion(router, *shared);
    track::registerPluginClips(router, *shared);
    track::registerSlices(router, *shared);
    track::registerSliceFiles(router, *shared);
    track::registerLfo(router, *shared);
    track::registerRouting(router, *shared);
    track::registerTrackMisc(router, *shared);
    track::registerMidiGuides(router, *shared);
    track::registerSynthPresets(router, *shared);
    track::registerSampling(router, *shared);
    track::registerPluginFreeze(router, *shared);
    track::registerPlugins(router, *shared);
    track::registerPluginPage(router, *shared);
    track::registerMidiFx(router, *shared);
    track::registerSendHint(router, *shared);
    track::registerDeck(router, *shared);
    track::registerTrackLive(router, *shared);
}
} // namespace app
