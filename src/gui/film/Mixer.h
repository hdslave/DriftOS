// From the boot film's decoded pictures to the pixels of a frame, 0xFFRRGGBB: colour, the splash's look into Home, and
// the grain that keeps slow shades smooth on a 16-bit screen.
//
// While the splash runs, the film brings two pictures a frame. One is the water itself, with nothing where Home shows
// through. The other says for every pixel how brightly Home is seen there (luma: 170 = as it is) and how far away the
// place is that is seen (chroma, from 128: to the right and down, `reach` pixels at 127). So the water bends the user's
// own Home, whatever is on it.
#pragma once

#include "gui/film/VideoDecoder.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace gui::film
{
// Home as the splash shows it, before the film's own light: a plane each of red, green and blue.
struct SeenHome
{
    struct Part
    {
        int first = 0, last = 0;
    };
    std::array<std::vector<std::uint8_t>, 3> colours;
    std::vector<Part> rows; // where Home is seen at all; the rest of a row means nothing
};

class HomeView
{
public:
    // sixteenBit: as the Mixer's. Every plane has this size, a multiple of eight across.
    HomeView(int width, int height, bool sixteenBit);

    // Home's colours as the screen will show them, so that where the water is still they stay what they are.
    void prepareHome(std::span<std::uint32_t> pixels) const;
    // home: width × height pixels, 0xXXRRGGBB, as prepareHome() leaves them. reach: in pixels.
    void look(const Planes& view, std::span<const std::uint32_t> home, float reach, SeenHome& out);

private:
    int width_, height_;
    bool sixteenBit_;
    std::vector<std::uint16_t> column_;       // between the rows
    std::vector<std::uint16_t> right_, down_; // a row of the way to what is seen, in 1/16 of its steps
};

class Mixer
{
public:
    // sixteenBit: the screen has 5, 6 and 5 bits a colour. Every pixel then is one of its own colours, dithered with a
    // still grain; a colour the screen has comes through as it is.
    Mixer(int width, int height, bool sixteenBit);

    // home: null where the frame has none. `mirrored`: left and right exchanged (the static that is repeated).
    void mix(const Planes& picture, const SeenHome* home, std::span<std::uint32_t> out, bool mirrored = false);
    // The same for the rows from `first` up to `last`. Every row stands alone: several Mixers can share a frame.
    void mixRows(const Planes& picture, const SeenHome* home, std::span<std::uint32_t> out, bool mirrored, int first,
                 int last);

private:
    int width_, height_;
    bool sixteenBit_;
    std::vector<std::uint8_t> cb_, cr_; // a row of chroma at the size of luma
    std::vector<std::uint16_t> column_; // between the rows
    std::array<std::vector<std::uint8_t>, 3> colours_;
};
} // namespace gui::film
