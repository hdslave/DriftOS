// The audio inputs a THRU track (track.input) or the sampler can take, as one code space shared by the parameters,
// the engine and the project file (ported from v1 core/audio/InputChannels.h, the decoding part; labels and stored
// strings stay with the services that write them).
//
//   code  label          engine input channels                  
//   0     LINE IN        0 / 1   the unit's INPUT L/R
//   1     LINE IN L      0       (mono)
//   2     LINE IN R      1       (mono)
//   3     per consumer:  THRU = LINE IN MONO (L+R summed); sampling = RESAMPLE (the master)
//   4+3j  USB a/b        4+2j / 5+2j  (a = 2j+1, b = 2j+2)
//   5+3j  USB a          4+2j  (mono)
//   6+3j  USB b          5+2j  (mono)        j = 0 … 15 → USB 1 … 32
//
// Engine input channels: 0/1 the unit's LINE IN, 2/3 the analog filter's return (never an input choice), 4 … 35 the
// USB interface's capture channels 1 … 32. A channel the running device does not have is absent (a null pointer):
// the code stays as chosen (a project keeps its routing when the interface is missing) and the input is silent.
#pragma once

namespace model::input
{
inline constexpr int kInLineL = 0, kInLineR = 1;     // engine input channel of the unit's INPUT L / R
inline constexpr int kInReturnL = 2, kInReturnR = 3; // the analog filter's return
inline constexpr int kInUsbFirst = 4;                // engine input channel of USB input 1
inline constexpr int kMaxUsbInputs = 32;
inline constexpr int kMaxInputs = kInUsbFirst + kMaxUsbInputs; // 36

inline constexpr int kCodeLine = 0, kCodeLineL = 1, kCodeLineR = 2, kCodeSpecial = 3;
inline constexpr int kCodeUsbFirst = 4;
inline constexpr int kCodeCount = kCodeUsbFirst + 3 * (kMaxUsbInputs / 2); // 52
inline constexpr int kCodeMax = kCodeCount - 1;

struct InputChoice
{
    int left = kInLineL, right = kInLineR;
    bool special = false; // THRU: sum L+R to mono; sampling: RESAMPLE (left/right unused)
    bool usb = false;
    bool mono = false;    // one channel (left == right), or the summed MONO
    int usbFirst = 0;     // USB channel number 1 … 32 of `left` (0 = not USB)
    int usbLast = 0;      // the highest USB channel number it needs
};

constexpr int clampCode(int code) noexcept { return code < 0 ? 0 : (code > kCodeMax ? kCodeMax : code); }

constexpr InputChoice decode(int code) noexcept
{
    code = clampCode(code);
    InputChoice c;
    switch (code)
    {
        case kCodeLine: return c;
        case kCodeLineL: c.right = kInLineL; c.mono = true; return c;
        case kCodeLineR: c.left = kInLineR; c.mono = true; return c;
        case kCodeSpecial: c.special = true; c.mono = true; return c;
        default: break;
    }
    const int u = code - kCodeUsbFirst;
    const int pair = u / 3, which = u % 3; // 0 = the pair, 1 = its odd channel, 2 = its even channel
    const int a = 2 * pair + 1;           // USB channel number of the pair's left
    c.usb = true;
    c.mono = which != 0;
    c.usbFirst = which == 2 ? a + 1 : a;
    c.usbLast = which == 1 ? a : a + 1;
    c.left = kInUsbFirst + c.usbFirst - 1;
    c.right = which == 0 ? c.left + 1 : c.left;
    return c;
}

// External Synth AUDIO IN (track.synthInput): the unit's INPUT 1-2 played through the track, as THRU plays them.
//   0 OFF, 1 IN 1-2 (stereo: LINE IN L/R), 2 IN 1 (mono: LINE IN L on both sides), 3 IN 2 (mono: LINE IN R)
inline constexpr int kSynthInputOff = 0, kSynthInputStereo = 1, kSynthInputIn1 = 2, kSynthInputIn2 = 3;
inline constexpr int kSynthInputMax = kSynthInputIn2;

// The input code (above) an AUDIO IN setting plays; -1 = OFF (and any value out of range).
constexpr int synthInputCode(int mode) noexcept
{
    switch (mode)
    {
        case kSynthInputStereo: return kCodeLine;
        case kSynthInputIn1: return kCodeLineL;
        case kSynthInputIn2: return kCodeLineR;
        default: return -1;
    }
}

// The stereo pair a code's channels belong to, as its code: LINE IN for LINE IN, L and R; a USB pair for its pair and
// either of its channels; 3 (MONO / RESAMPLE) is its own. Takes of one pair can record together (LIVE SAMPLING).
constexpr int pairOf(int code) noexcept
{
    code = clampCode(code);
    if (code <= kCodeLineR)
        return kCodeLine;
    if (code == kCodeSpecial)
        return code;
    return kCodeUsbFirst + (code - kCodeUsbFirst) / 3 * 3;
}
// A mono code's channel in its pair: 0 = the left (LINE IN L, USB a), 1 = the right (LINE IN R, USB b); 0 otherwise.
constexpr int sideOf(int code) noexcept
{
    code = clampCode(code);
    if (code == kCodeLineR)
        return 1;
    return code >= kCodeUsbFirst && (code - kCodeUsbFirst) % 3 == 2 ? 1 : 0;
}
static_assert(decode(kCodeLine).left == kInLineL && decode(kCodeLine).right == kInLineR);
static_assert(pairOf(kCodeLineR) == kCodeLine && pairOf(kCodeUsbFirst + 5) == kCodeUsbFirst + 3);
static_assert(sideOf(kCodeLineR) == 1 && sideOf(kCodeLineL) == 0 && sideOf(kCodeUsbFirst + 5) == 1);
static_assert(decode(kCodeUsbFirst).left == kInUsbFirst && decode(kCodeUsbFirst).right == kInUsbFirst + 1);
static_assert(decode(kCodeMax).usbFirst == kMaxUsbInputs && decode(kCodeMax).left == kMaxInputs - 1);
} // namespace model::input
