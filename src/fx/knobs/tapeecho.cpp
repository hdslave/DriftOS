// Parameter catalogue of TAPE ECHO (tristantinus's SP-16 APP; engine side fx/effects/TapeEcho.*, descriptor
// "tapeecho", knobs fx.tapeecho.<key>). The original's knobs and readouts:
//   k0 TIME      Family::TapeEcho: FREE 10 … 2950 ms (10·295^(i/100), i = 0 … 100); SYNC (`<id>.div`) 14 note values
//                1/32 … 1BAR with triplets and dotted values, labelled as in the original
//   k1 FEEDBACK  0 … 110 (past 100 the tape saturates instead of running away)
//   k2 TONE      0 … 100 (the loop's low-pass, 1.5 … 12 kHz)
//   k3 DRIVE     0 … 100 (tape saturation)
//   k4 FLUTTER   0 … 100 (wow, flutter and drift)
//   k5 MIX       0 … 100 % (the shell's crossfade, the original's law)
// Option SYNC (the model's `sync` field), on by default as in the original. Defaults are the original's (FEEDBACK 40,
// TONE 60, DRIVE 30, FLUTTER 30, TIME 1/8D in SYNC: the FREE default 381 ms converts to 1/8D at 120 BPM, which is what
// a new slot stores while SYNC is on); MIX is ours (the original's insert MIX 0 was never confirmed): 30 %, REVERB's
// insert default. The track inserts only, as in the SP-16 APP (the send and master defaults are REVERB's too, unused
// while it stays off the buses).
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kPercent{0, 101};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}
int fmtFeedback(float v, char* b, int n) noexcept // 0 … 110 as the original's readout
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d",
                                static_cast<int>(1.1f * static_cast<float>(stepIndex(v, kPercent)) + 0.5f)));
}
int fmtAmount(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d", stepIndex(v, kPercent)));
}

constexpr float kTimeDefault = 0.64f; // 381 ms FREE; 1/8D in SYNC at 120 BPM (the original's SYNC default)

constexpr EffectParamDef kParams[] = {
    {.key = "time",
     .label = "TIME",
     .shortLabel = "TIME",
     .k = 0,
     .free = {0, 101},
     .sync = {0, 14},
     .family = Family::TapeEcho,
     .defInsert = kTimeDefault,
     .defSend = kTimeDefault,
     .defMaster = kTimeDefault},
    {.key = "feedback",
     .label = "FEEDBACK",
     .shortLabel = "FEEDBACK",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.4f,
     .defSend = 0.4f,
     .defMaster = 0.4f,
     .format = &fmtFeedback},
    {.key = "tone",
     .label = "TONE",
     .shortLabel = "TONE",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.6f,
     .defSend = 0.6f,
     .defMaster = 0.6f,
     .format = &fmtAmount},
    {.key = "drive",
     .label = "DRIVE",
     .shortLabel = "DRIVE",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 0.3f,
     .defMaster = 0.3f,
     .format = &fmtAmount},
    {.key = "flutter",
     .label = "FLUTTER",
     .shortLabel = "FLUTTER",
     .k = 4,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 0.3f,
     .defMaster = 0.3f,
     .format = &fmtAmount},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 1.0f,
     .defMaster = 0.5f,
     .format = &fmtPercent},
};
constexpr EffectOptionDef kOptions[] = {
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC", .defInsert = 1.0f, .defSend = 1.0f, .defMaster = 1.0f},
};
} // namespace

const EffectParamSet kTapeEchoParamSet{"tapeecho", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
