#include "gui/screens/miditrack/MidiCcStrip.h"

#include "gui/screens/TrackInfo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
constexpr int kCards = base::kKnobs;
constexpr std::array<std::string_view, kCards> kCc1Num = {
    {{}, {}, "midi.cc1.p3.cc", "midi.cc1.p4.cc", "midi.cc1.p5.cc", "midi.cc1.p6.cc"}};
constexpr std::array<std::string_view, kCards> kCc1Act = {{"midi.pitchBendActive", "midi.aftertouchActive",
                                                           "midi.cc1.p3.active", "midi.cc1.p4.active",
                                                           "midi.cc1.p5.active", "midi.cc1.p6.active"}};
constexpr std::array<std::string_view, kCards> kCc2Num = {
    {"midi.cc2.p1.cc", "midi.cc2.p2.cc", "midi.cc2.p3.cc", "midi.cc2.p4.cc", "midi.cc2.p5.cc", "midi.cc2.p6.cc"}};
constexpr std::array<std::string_view, kCards> kCc2Act = {{"midi.cc2.p1.active", "midi.cc2.p2.active",
                                                           "midi.cc2.p3.active", "midi.cc2.p4.active",
                                                           "midi.cc2.p5.active", "midi.cc2.p6.active"}};
constexpr std::array<int, kCards> kCc1Defaults = {{-1, -2, 7, 1, 2, 10}};    // MID-041 (−1 Pitch Bend, −2 After Touch)
constexpr std::array<int, kCards> kCc2Defaults = {{71, 72, 73, 74, 75, 76}}; // MID-042
#define APP_CC_KEYS(Bank, Suffix) { \
    "midi." Bank ".p1" Suffix, "midi." Bank ".p2" Suffix, "midi." Bank ".p3" Suffix, \
    "midi." Bank ".p4" Suffix, "midi." Bank ".p5" Suffix, "midi." Bank ".p6" Suffix }
constexpr std::array<std::string_view, kCards> kCc3Num = APP_CC_KEYS("cc3", ".cc");
constexpr std::array<std::string_view, kCards> kCc4Num = APP_CC_KEYS("cc4", ".cc");
constexpr std::array<std::string_view, kCards> kCc3Act = APP_CC_KEYS("cc3", ".active");
constexpr std::array<std::string_view, kCards> kCc4Act = APP_CC_KEYS("cc4", ".active");
constexpr std::array<std::string_view, kCards> kCc3Mode = APP_CC_KEYS("cc3", ".mode");
constexpr std::array<std::string_view, kCards> kCc4Mode = APP_CC_KEYS("cc4", ".mode");
#undef APP_CC_KEYS
constexpr std::array kCcNumbers {&kCc1Num, &kCc2Num, &kCc3Num, &kCc4Num};
constexpr std::array kCcActives {&kCc1Act, &kCc2Act, &kCc3Act, &kCc4Act};
constexpr int kSevenBitMax = 127, kFourteenBitMax = 16383, kFourteenBitCcMsbMax = 31;
constexpr std::array kNumberMax {kSevenBitMax, kFourteenBitCcMsbMax, kFourteenBitMax};

constexpr std::array kCcModes {&kCc3Mode, &kCc4Mode};

int read(ScreenHost& host, std::string_view key, int fallback = 0)
{
    return static_cast<int>(std::lround(trackParam(host, key, host.state().selectedTrack,
                                                  static_cast<float>(fallback))));
}
void write(ScreenHost& host, std::string_view key, int value)
{
    setTrackParam(host, key, host.state().selectedTrack, static_cast<float>(value));
}
} // namespace

std::string_view MidiCcStrip::numberKey(int page, int column)
{
    return (*kCcNumbers[static_cast<std::size_t>(page - 1)])[static_cast<std::size_t>(column)];
}

std::string_view MidiCcStrip::modeKey(int page, int column)
{
    return (*kCcModes[static_cast<std::size_t>(page - 3)])[static_cast<std::size_t>(column)];
}

int MidiCcStrip::mode(int page, int column) const
{
    return page < 3 ? 0 : std::clamp(read(*host_, modeKey(page, column)), 0, 2);
}

int MidiCcStrip::numberMax(int page, int column) const
{
    return kNumberMax[static_cast<std::size_t>(mode(page, column))];
}

int MidiCcStrip::number(int page, int column) const
{
    const auto index = static_cast<std::size_t>(column);
    const auto key = numberKey(page, column);
    if (page >= 3)
        return std::clamp(read(*host_, key), 0, numberMax(page, column));
    const int fallback = (page == 1 ? kCc1Defaults : kCc2Defaults)[index];
    return key.empty() ? fallback : read(*host_, key, fallback);
}

bool MidiCcStrip::active(int page, int column) const
{
    const auto key = (*kCcActives[static_cast<std::size_t>(page - 1)])[static_cast<std::size_t>(column)];
    return trackFlag(*host_, key, host_->state().selectedTrack);
}

void MidiCcStrip::toggleActive(int page, int column)
{
    const auto key = (*kCcActives[static_cast<std::size_t>(page - 1)])[static_cast<std::size_t>(column)];
    write(*host_, key, active(page, column) ? 0 : 1);
}

void MidiCcStrip::column(int page, int index, ParamColumnModel& c, const SynthCcNames* names, bool showAddress) const
{
    if (c.spec == nullptr)
        return;
    const auto i = static_cast<std::size_t>(index);
    const auto ccMode = static_cast<std::size_t>(mode(page, index));
    auto& spec = specs_[i];
    spec = *c.spec;
    if (names != nullptr && ! (*names)[static_cast<std::size_t>(page - 1)][i].empty())
    {
        spec.label = (*names)[static_cast<std::size_t>(page - 1)][i];
        c.mappedName = true;
    }
    else if (showAddress && ! numberKey(page, index).empty())
    {
        auto& label = labels_[i];
        const auto type = kModes[ccMode];
        std::snprintf(label.data(), label.size(), "%.*s %d", static_cast<int>(type.size()), type.data(),
                      number(page, index));
        spec.label = label.data();
    }
    if (page >= 3)
    {
        spec.maxValue = static_cast<float>(ccMode == 0 ? kSevenBitMax : kFourteenBitMax);
        c.value = spec.clamp(c.value);
    }
    c.spec = &spec;
    c.inactive = ! active(page, index);
}

bool MidiCcStrip::turn(int page, int index, int detents, bool fine) const
{
    if (host_->state().stepHeld > 0)
        return false; // step locks use the shell's normal value editing
    if (page >= 3)
    {
        const auto key = MidiCcStrip::page(page).columns[static_cast<std::size_t>(index)];
        const bool highResolution = mode(page, index) != 0;
        const int step = highResolution && ! fine ? kSevenBitMax + 1 : 1;
        const int limit = highResolution ? kFourteenBitMax : kSevenBitMax;
        write(*host_, key, std::clamp(read(*host_, key) + detents * step, 0, limit));
        return true;
    }
    const auto key = numberKey(page, index);
    if (! fine || key.empty())
        return false; // write the value, including fine Pitch Bend and After Touch
    write(*host_, key, std::clamp(number(page, index) + detents, 0, kSevenBitMax));
    return true;
}
} // namespace gui::screens
