// The audio inputs a THRU track's SOURCE (track.input) or the sampler's SOURCE (sampling.source) can name, as the
// running devices offer them (view "audio.inputs", kept current by the app from app/ExtAudioHost): the unit's LINE IN
// (INTERNAL) and the USB interface chosen in UTILITY › AUDIO DEVICE › AUDIO INTERFACE (EXTERNAL), by name. Null view
// (tests, a host without it): nothing is known, every source counts as present and the USB side is unnamed.
//
// The code space is model/InputCodes.h's (0–51; the GUI does not include model, so it is decoded here): 0 LINE IN L/R,
// 1 L, 2 R, 3 per use (THRU: L+R summed to mono; sampling: RESAMPLE, the master), then per USB pair j = 0 … 15:
// 4 + 3j the pair (2j+1)/(2j+2), 5 + 3j its odd channel, 6 + 3j its even channel. The sampler's go on: 52 + t = track
// t + 1's own output, after its fader (sourceTrack). The texts:
//   sourceDevice   which side a code is on                    INTERNAL | EXTERNAL | TRACK
//   sourceChannel  the channel(s), with STEREO / MONO          "L/R STEREO", "L+R MONO" | "MASTER OUT", "IN 3/4 STEREO",
//                                                              "TRACK 5 OUT"
//   sourceShort    one line without the device's name          "LINE IN L", "LINE IN L+R" | "RESAMPLE", "USB 3/4",
//                  (the knob strips' SOURCE columns)           "TRACK 5 OUT"
#pragma once

#include "base/Limits.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace gui::popups
{
inline constexpr std::string_view kInputSourcesView = "audio.inputs";
inline constexpr std::string_view kSourcePopup = "track.source";            // THRU SOURCE
inline constexpr std::string_view kSamplingSourcePopup = "sampling.source"; // SAMPLING SOURCE

// Who takes the input: code 3 means L+R summed for a THRU track, RESAMPLE (the master, always there) for the sampler;
// an input tap (AUDIO IN SOURCE: AUDIO INPUT BPM, AUDIO IN sync) is not offered code 3 (it hears the inputs only).
enum class SourceUse : std::uint8_t
{
    Thru,
    Sampling,
    Monitor
};

inline constexpr int kSourceLine = 0, kSourceLineL = 1, kSourceLineR = 2, kSourceLineSum = 3, kSourceUsbFirst = 4;
inline constexpr int kSourceUsbChannels = 32; // lint-ok: USB input channels (16 pairs), not a track count
inline constexpr int kSourceCodeMax = kSourceUsbFirst + 3 * (kSourceUsbChannels / 2) - 1; // 51
inline constexpr int kSourceTrackFirst = kSourceCodeMax + 1;                               // 52 = TRACK 1 (the sampler)
inline constexpr int kSourceSamplerMax = kSourceTrackFirst + base::kTracks - 1;            // 67

struct SourceCode
{
    bool usb = false, mono = false;
    int lineChannels = 0; // LINE IN channels it needs: 1 (L), 2 (R, L/R, L+R)
    int usbFirst = 0;     // USB channel number 1 … 32 of its first channel (0 = LINE IN)
    int usbLast = 0;      // the highest USB channel it needs
};

constexpr int clampSource(int code) noexcept
{
    return code < 0 ? 0 : (code > kSourceCodeMax ? kSourceCodeMax : code);
}

// The code a use can hold: only the sampler records a track.
constexpr int clampSource(int code, SourceUse use) noexcept
{
    if (use != SourceUse::Sampling)
        return clampSource(code);
    return code < 0 ? 0 : (code > kSourceSamplerMax ? kSourceSamplerMax : code);
}
// The track (1 … 16) whose output a sampler code records, 0 = an input or RESAMPLE.
constexpr int sourceTrack(int code) noexcept
{
    return code >= kSourceTrackFirst && code <= kSourceSamplerMax ? code - kSourceTrackFirst + 1 : 0;
}
// The sampler records DriftOS itself (RESAMPLE or a track), not an input.
constexpr bool sourceInternal(int code) noexcept { return code == kSourceLineSum || sourceTrack(code) > 0; }

constexpr SourceCode decodeSource(int code) noexcept
{
    SourceCode c;
    if (sourceTrack(code) > 0) // no input channel
        return c;
    code = clampSource(code);
    if (code < kSourceUsbFirst)
    {
        c.mono = code != kSourceLine;
        c.lineChannels = code == kSourceLineL ? 1 : 2;
        return c;
    }
    const int u = code - kSourceUsbFirst, a = 2 * (u / 3) + 1, which = u % 3; // 0 = the pair, 1 = odd, 2 = even
    c.usb = true;
    c.mono = which != 0;
    c.usbFirst = which == 2 ? a + 1 : a;
    c.usbLast = which == 1 ? a : a + 1;
    return c;
}

struct InputSourcesView
{
    enum class State : std::uint8_t
    {
        None,         // no USB interface chosen (AUDIO INTERFACE = INTERNAL)
        NotConnected, // chosen, not plugged in (or lost)
        Connecting,   // found, opening
        Running
    };
    int lineInputs = 2;        // the unit's LINE IN channels the master device delivers (0 = none: LINE IN is silent)
    std::string interfaceName; // the chosen interface ("" with State::None)
    State state = State::None;
    int usbInputs = 0;  // the running interface's capture channels (0 unless Running)
    bool operator==(const InputSourcesView&) const = default;
    int usbOutputs = 0; // its playback channels (0 unless Running): the tracks' USB OUT channels 1–8
};

enum class SourceDevice : std::uint8_t
{
    Internal,
    External,
    Track // the sampler: one of the 16 tracks
};

constexpr SourceDevice sourceDevice(int code) noexcept
{
    if (sourceTrack(code) > 0)
        return SourceDevice::Track;
    return decodeSource(code).usb ? SourceDevice::External : SourceDevice::Internal;
}

// Whether the running devices deliver `code` (null view: unknown, so yes).
constexpr bool sourcePresent(const InputSourcesView* v, int code, SourceUse use = SourceUse::Thru) noexcept
{
    if (v == nullptr || (use == SourceUse::Sampling && sourceInternal(code)))
        return true;
    const auto c = decodeSource(code);
    if (! c.usb)
        return v->lineInputs >= c.lineChannels;
    return v->state == InputSourcesView::State::Running && c.usbLast <= v->usbInputs;
}

// "L/R STEREO", "L MONO", "R MONO", "L+R MONO" (sampling: "MASTER OUT", "TRACK 5 OUT"); "IN 3/4 STEREO", "IN 5 MONO".
inline std::string_view sourceChannel(int code, char* buf, int size, SourceUse use = SourceUse::Thru) noexcept
{
    const auto c = decodeSource(code);
    const auto n = static_cast<std::size_t>(size > 0 ? size : 0);
    int len = 0;
    if (const int t = sourceTrack(code); t > 0)
        len = std::snprintf(buf, n, "TRACK %d OUT", t);
    else if (c.usb)
        len = c.mono ? std::snprintf(buf, n, "IN %d MONO", c.usbFirst)
                     : std::snprintf(buf, n, "IN %d/%d STEREO", c.usbFirst, c.usbLast);
    else
    {
        static constexpr std::string_view kLine[] = {"L/R STEREO", "L MONO", "R MONO", "L+R MONO"};
        const auto s = use == SourceUse::Sampling && clampSource(code) == kSourceLineSum ? std::string_view("MASTER OUT")
                                                                                          : kLine[clampSource(code)];
        len = std::snprintf(buf, n, "%.*s", static_cast<int>(s.size()), s.data());
    }
    return {buf, static_cast<std::size_t>(len < 0 ? 0 : (len < size ? len : size - 1))};
}

// "LINE IN", "LINE IN L", "LINE IN R", "LINE IN L+R" (sampling: "RESAMPLE", "TRACK 5 OUT"); "USB 3/4", "USB 5".
inline int sourceShort(int code, char* buf, int size, SourceUse use = SourceUse::Thru) noexcept
{
    const auto c = decodeSource(code);
    const auto n = static_cast<std::size_t>(size > 0 ? size : 0);
    if (const int t = sourceTrack(code); t > 0)
        return std::snprintf(buf, n, "TRACK %d OUT", t);
    if (c.usb)
        return c.mono ? std::snprintf(buf, n, "USB %d", c.usbFirst)
                      : std::snprintf(buf, n, "USB %d/%d", c.usbFirst, c.usbLast);
    static constexpr std::string_view kLine[] = {"LINE IN", "LINE IN L", "LINE IN R", "LINE IN L+R"};
    const auto s = use == SourceUse::Sampling && clampSource(code) == kSourceLineSum ? std::string_view("RESAMPLE")
                                                                                      : kLine[clampSource(code)];
    return std::snprintf(buf, n, "%.*s", static_cast<int>(s.size()), s.data());
}

// The code of USB channel(s): a pair from its odd channel `first` (1, 3, …), a mono channel `ch` (1 … 32).
constexpr int usbPairCode(int first) noexcept
{
    return kSourceUsbFirst + 3 * ((first - 1) / 2);
}
constexpr int usbMonoCode(int ch) noexcept
{
    return kSourceUsbFirst + 3 * ((ch - 1) / 2) + ((ch - 1) % 2 == 0 ? 1 : 2);
}

// A track's code (1 … 16), the sampler's only.
constexpr int trackCode(int track) noexcept { return kSourceTrackFirst + track - 1; }

static_assert(sourceTrack(kSourceSamplerMax) == base::kTracks && sourceTrack(kSourceCodeMax) == 0);
static_assert(decodeSource(usbPairCode(3)).usbFirst == 3 && decodeSource(usbPairCode(3)).usbLast == 4);
static_assert(decodeSource(usbMonoCode(4)).usbFirst == 4 && decodeSource(usbMonoCode(4)).mono);
static_assert(decodeSource(usbMonoCode(5)).usbLast == 5 && decodeSource(kSourceCodeMax).usbFirst == 32);
} // namespace gui::popups
