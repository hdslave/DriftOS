// What UTILITY and its sub-pages show that the GUI cannot know itself (v1 ui/screens/utility/UtilityEnv.h; 07-ui-design/
// screens/utility.md: INFORMATION, AUDIO DEVICE, MIDI PORTS, CONTROLLERS, LIBRARY LOCATIONS): the view "utility", kept
// current by the app (device providers, the preferences). Null (tests, a platform without these) = every provider
// empty: the rows show "—", MIDI PORTS "NO MIDI PORT", LIBRARY LOCATIONS an empty root — v1's state without providers.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens::utility
{
inline constexpr std::string_view kUtilityView = "utility";

struct LibraryLocation
{
    std::string label, path;
    bool removable = false; // an extra location the user added (LIBRARY LOCATIONS lets it be removed)
};

// One option of AUDIO INTERFACE: INTERNAL (key "") first, then each connected USB interface by name, then the saved
// one when it is not connected ("<name> (NOT CONNECTED)"). key = the interface's name|usbid (the preference
// "audio.interface"), path = its USB path (the tie-breaker between two identical ones).
struct AudioInterfaceChoice
{
    std::string label, key, path;
    bool connected = true;
    bool operator==(const AudioInterfaceChoice&) const = default;
};

struct UtilityView
{
    std::string version;      // INFORMATION › Version No.; empty = "—"
    double diskBytes = -1;    // DISK SPACE: free bytes of the library volume (< 0 = unknown, "—")
    std::string audioDevice;  // the running device ("alsa-direct hw:…"); empty = "—"
    std::string audioFormat;  // SAMPLE RATE ("44.1 kHz"); empty = "—"
    std::string inputs;       // INPUT CHANNELS ("LINE IN 1–2"); empty = "—"
    std::string filter;       // FILTER: the analog filter loop or its digital model; empty = "—"
    std::vector<AudioInterfaceChoice> interfaces; // AUDIO INTERFACE's options (empty = INTERNAL only)
    std::string interfaceKey; // the preference "audio.interface" (the chosen option's key; "" = INTERNAL)
    std::vector<std::string> midiPorts; // output port names, port 1 first (MIDI PORTS, SYNC SOURCE)
    int controllers = -1;               // connected controllers (−1 = unknown, "—")
    bool unitAudio = false;
    std::string driftnetStatus;
    std::string webCode, webAddress; // web display status and address; status is empty without a display service
    std::map<std::string, std::string, std::less<>> audioOverrides; // explicit launch values shown by the SP-16 menu
    bool keyboard = true;               // a computer keyboard drives this platform: the KEYBOARD MAP row is offered
    bool backlight = false;             // the platform drives the display's backlight: LCD BRIGHTNESS is offered
    bool standby = false;               // the platform has a standby: AUTO STANDBY is offered
    bool touchCalibration = false;
    bool settableClock = false;
    std::string clockStatus;
    bool clockSyncing = false;
    bool temperature = false;           // the platform reads a CPU / SoC temperature: CPU TEMP is offered
    bool savePlace = false;             // started from a start menu with an internal storage: SAVE TO is offered
    bool bootmenu = false;              // launching from bootmenu: EXIT TO BOOTMENU is offered
    bool bootFilm = false;              // a film to play at start-up is installed: BOOT FILM is offered
    bool files = false;                 // Files can browse the current document's library and removable storage
    std::vector<LibraryLocation> libraryLocations; // root first
    std::vector<std::string> savedLocations;       // the preference list "library.locations" (extra folders)
    int selectedLocation = -1;                     // the last library.selectLocation (the REMOVE popup's subject)
    std::function<void(std::string_view)> addLocation; // ADD LOCATION's folder (null: not offered)
    // AUDIO DEVICE's rows of the chosen interface (empty = not shown): STATE, LATENCY, DRIFT, DROPS, USB ROUTING
    // (which device channels carry the engine's outputs and which USB inputs the project uses).
    std::uint16_t outputScope = 0; // saved channel map of the chosen interface
    int interfaceOutputs = 0;      // available playback channels while running
    bool interfaceBusy = false;
    std::string interfaceState, interfaceLatency, interfaceDrift, interfaceDrops, interfaceRouting;
    // The MIDI / AS-1 tracks of the current scene (bit = track): CHANNEL MAPPING (MIDI IN) warns on a track that
    // listens where one of them sends (a synth that echoes its input would play it back into the unit).
    std::uint16_t noteTracks = 0;
};
} // namespace gui::screens::utility
