// NOTE editor, message thread only. Project steps store the resolved pitches, never bank indices.
#pragma once

#include "domain/StepEdits.h"
#include "model/Enums.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace domain::chords
{
using Keys = std::vector<int>;
struct Shape
{
    Keys keys;
    int root = -1; // pitch class or automatic
    std::string name;
};
struct Controls
{
    int transpose = 0, extend = 0, invert = 0, spread = 0, voices = 0, strum = 0;
};
struct Result
{
    Shape shape;
    std::string error;
};
struct Bank
{
    std::string title, category;
    std::vector<Shape> pads;
};

inline constexpr std::array extensions{"Off",  "6th",  "7th",     "Maj 7", "Add 9", "9th",   "Maj 9", "6/9",
                                       "11th", "13th", "Add #11", "Fifth", "Major", "Minor", "Sus 2", "Sus 4"};
inline constexpr std::array spreads{"Played", "Open", "Drop 2", "Wide"};
std::string pitch(int key);
int rootOf(const Shape&);
std::string symbol(const Shape&);
Result build(Shape played, Controls);
std::vector<Bank> library(std::string_view user, std::string_view midi = {});
bool write(edit::CommandBus&, TrackPattern, int step, const Keys&, int strum, int velocity, double length);
bool assign(edit::CommandBus&, TrackPattern, const Keys&, int strum);
} // namespace domain::chords
