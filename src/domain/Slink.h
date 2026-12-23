#pragma once

#include <array>
#include <string_view>

namespace model
{
struct Pattern;
struct Track;
}

namespace domain::slink
{
struct Step
{
    int pitch = 0;
    bool gate = false, accent = false, slide = false;
    int fine = 0; // 1/128 semitone relative to pitch
};
struct Score
{
    std::array<Step, 32> steps {};
    int count = 16, division = 5, resetBars = 0;
    double gate = 0.5, swing = 0.5;
    bool applet = false, precise = false;
};
struct Options
{
    bool merge = false, once = false, accents = true, slides = true, swing = true, notes = true;
};
struct Report
{
    std::string_view error;
    int written = 0, skipped = 0, replaced = 0;
    bool rounded = false, appletSlide = false, truncated = false;
};
int midiPitch(std::string_view name) noexcept;
// Operates on a private copy. Discard the copy on error.
Report print(model::Pattern&, const model::Track&, int track, int length, int projectSwing, const Score&, Options);
}
