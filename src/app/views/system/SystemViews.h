// The System area's parts in app/views/system/ (registered by app/views/SystemArea.cpp).
#pragma once

namespace app
{
class UiRouter;
struct AppContext;

// UTILITY › CONTROLLERS and KEYBOARD MAP (Controllers.cpp): the views "utility.controllers" / "utility.keyboardMap",
// the controllers.* and keyboard.* commands.
void registerControllerPages(UiRouter&, AppContext&);
void registerFilesApp(UiRouter&, AppContext&);
// UTILITY › SYSTEM › SONG DATA (SongData.cpp): the view and the commands "songData.*" over the deck host's song store.
void registerSongData(UiRouter&, AppContext&);
// UTILITY's CONTROLLERS row: connected controllers, −1 = no controller layer.
int controllerCount(const AppContext&);
} // namespace app
