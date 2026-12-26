// A decoder for the pictures of an MPEG-1 video stream (ISO/IEC 11172-2), written for the boot film (gui/film/Film.h):
// I and P pictures, 4:2:0, both sides a multiple of 16. B and D pictures are refused.
//
// It is given one coded picture at a time and writes it into planes the caller owns, so a player can decode ahead into
// a ring. The data comes from a memory stick: nothing in it is trusted. Reads stop at the end of the data, motion
// vectors may not leave the reference picture, and whatever does not decode returns false.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gui::film
{
// One decoded picture: luma width × height, both chroma planes half that size each way, rows without gaps.
struct Planes
{
    int width = 0, height = 0;
    std::vector<std::uint8_t> y, cb, cr;

    void allocate(int w, int h);
};

class VideoDecoder
{
public:
    // Both sides a multiple of 16.
    VideoDecoder(int width, int height);

    // Decodes `data` (a picture; a sequence header with its matrices may come before it) into `out`, which must have
    // been allocated at the decoder's size. A P picture is predicted from the `out` of the call before, which must
    // still hold it. After a failure the next picture must be an I picture.
    bool decode(std::span<const std::uint8_t> data, Planes& out);

private:
    struct Bits;

    bool sequenceHeader(Bits& bits);
    bool pictureHeader(Bits& bits);
    bool slice(Bits& bits);
    bool vectorPart(Bits& bits, int& value) const;
    bool predict(int column, int row, int vx, int vy);
    bool intraBlock(Bits& bits, int index, int scale, int column, int row);
    bool interBlock(Bits& bits, int index, int scale, int column, int row);

    int width_, height_, columns_, macroblocks_;
    std::array<std::uint8_t, 64> intraMatrix_{}, interMatrix_{}; // in zigzag order, as a stream brings them
    bool haveSequence_ = false, predicted_ = false, fullPel_ = false;
    int vectorBits_ = 0;
    int next_ = 0; // the macroblock the next slice has to begin with
    std::array<int, 3> dc_{};
    std::array<std::int16_t, 64> coefficients_{}; // all zero between blocks
    Planes* out_ = nullptr;
    const Planes* reference_ = nullptr;
};
} // namespace gui::film
