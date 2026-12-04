// The send hint: a track whose SEND AMOUNT something modulates while its send cannot be heard in the scene (ported
// from tristantinus's SP-16 APP, its own code: the idea and the once-per-change monitor; the rules here are
// hdslaveOS's FX modes and send taps).
//
//   modulated    the track's LFO DEST, DEST 2, ENV DEST or AT DEST is SEND AMOUNT; or it is a sample track using
//                AT MAPPINGS and an AFTERTOUCH SETTING place targets SEND AMOUNT; or a touch strip USER row targets
//                SEND AMOUNT while the strip acts on the track (STRIP ACTS ON = ALL TRACKS: every track; else the
//                selected one). MIDI and AS-1 tracks are left out: their SEND is the MIDI MIXER's CC, the device
//                plays it.
//   not heard    FX MODE = MASTER (the scene's SEND FX is disabled, so the send bus is silent, FX-008); the scene's
//                SEND FX is NONE (the send bus has no dry path, FX-003); the project's SEND return is 0; or the
//                track's send is tapped POST fader and the track VOLUME is 0.
//
// Monitor::poll reports a track once, when its state changes into "modulated and not heard" (a target picked while
// the send is off, or FX MODE / SEND FX / the return / VOLUME / SEND TAP changing while a target exists); never
// again until it changes, never while the send is heard. Tracks that change into the same reason in one poll are
// told together; one with another reason is told at the next poll. reset() after a project opens makes the state it opens
// with a change. Pure: reads the model only. Message thread.
#pragma once

#include "base/Limits.h"

#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

namespace model
{
struct Project;
}

namespace domain::sendhint
{
// The reasons, as the hint shows them.
inline constexpr std::string_view kFxModeMaster = "FX MODE is MASTER", kSendFxNone = "SEND FX is NONE",
                                  kReturnZero = "SEND RETURN is 0", kPostVolumeZero = "POST tap, VOLUME 0";
inline constexpr std::array<std::string_view, 4> kReasons {kFxModeMaster, kSendFxNone, kReturnZero, kPostVolumeZero};

// Something moves the track's SEND AMOUNT (scene 0-based, track 0-based); `stripActs` = the touch strip acts on it.
bool modulated(const model::Project&, int scene, int track, bool stripActs);
// Why the track's send cannot be heard in the scene (one of kReasons), "" when it can.
std::string_view silentReason(const model::Project&, int scene, int track);

class Monitor
{
public:
    struct Hint
    {
        int track = -1; // 0-based, −1 = nothing to report
        std::string_view reason {};
        std::uint16_t tracks = 0; // every track told (bit t = track t); `track` is the first
    };
    // The tracks whose state just changed into "modulated and not heard" for the first one's reason. `selected` = the
    // selected track (0-based), `applyTo` = STRIP ACTS ON (model/RibbonLaw.h ApplyTo).
    Hint poll(const model::Project&, int scene, int selected, int applyTo);
    void reset() noexcept { last_.fill({}); }

private:
    std::array<std::string_view, base::kTracks> last_ {};
};

// The hint as the toast and the log show it: "Track 3 SEND mod silent: FX MODE is MASTER", or "4 tracks SEND mod
// silent: …" for several (inline: the GUI's snapshot tests measure it).
inline std::string message(const Monitor::Hint& h)
{
    const int n = std::popcount(static_cast<unsigned>(h.tracks | (h.track >= 0 ? 1u << h.track : 0u)));
    return (n > 1 ? std::to_string(n) + " tracks" : "Track " + std::to_string(h.track + 1)) + " SEND mod silent: " +
           std::string(h.reason);
}
} // namespace domain::sendhint
