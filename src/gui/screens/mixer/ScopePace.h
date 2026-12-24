// OSCILLOSCOPE's time. The samples come in blocks of the audio's, and a picture is made now a little early, now a
// little late: drawn up to the newest sample each time, one picture would get 704 of them and the next 768, and with a
// TRAIL of one frame the figure would grow and shrink. ScopePace gives every picture the samples of one refresh of the
// display (of two, when one went by without a picture), as close behind the newest as they come evenly.
//
// A picture still begins where the last one ended: no sample is left out and none comes twice.
#pragma once

#include <cstdint>

namespace gui::screens
{
class ScopePace
{
public:
    // A picture at `nowMs` of a take whose samples are first … total − 1: where its samples end. `anew`: at the newest,
    // whatever came before. `held`: where the last picture's did.
    std::uint64_t step(std::uint64_t first, std::uint64_t total, double rate, double nowMs, bool held,
                       bool anew) noexcept;
    // The time from the last picture to this one, in whole refreshes. 0: it takes the place of the last one, which came
    // so late that the display has not shown it for its time yet, and shows the same.
    float seconds() const noexcept { return static_cast<float>(refreshes_ * refreshMs_ * 0.001); }
    float refresh() const noexcept { return static_cast<float>(refreshMs_ * 0.001); } // seconds
    // There are samples a later picture will show.
    bool behind(std::uint64_t total) const noexcept { return static_cast<double>(total) > end_ + 0.5; }

private:
    double refreshMs_ = 1000.0 / 60.0; // measured
    double atMs_ = 0.0, refreshAtMs_ = 0.0, refreshes_ = 1.0;
    double end_ = 0.0, ahead_ = 0.0; // ahead_: what each picture takes on top, to come closer to the newest
    double least_ = 1e18;            // samples waiting after a picture, over the last kSpan of them
    int pictures_ = 0;
    int odd_ = 0; // pictures in a row far from a whole number of refreshes after the last: − early, + late
};
} // namespace gui::screens
