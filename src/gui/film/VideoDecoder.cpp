#include "gui/film/VideoDecoder.h"

#include "base/simd/VideoBlocks.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace gui::film
{
namespace
{
// Where the coefficients of a block go in the order they come, each place 8 x + y (base/simd/VideoBlocks.h).
constexpr auto kPlaces = []
{
    constexpr std::array<std::uint8_t, 64> zigzag{0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                                  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                                  35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                                  58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    auto places = zigzag;
    for (auto& p : places)
        p = static_cast<std::uint8_t>((p & 7) << 3 | p >> 3); // lint-ok: a column of eight
    return places;
}();

// The standard's intra matrix for a stream that brings none, in zigzag order; the other one is 16 throughout.
constexpr std::array<std::uint8_t, 64> kIntraMatrix{8,  16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27,
                                                    27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
                                                    29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34,
                                                    35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83};

// ---- the code tables ---------------------------------------------------------------------------------------------
// Each table is written as the standard prints it, code and meaning, and spread out at compile time over every value
// the next bits can have.
struct Code
{
    const char* bits;
    int value;
};

struct Entry
{
    std::int16_t value = 0;
    std::uint8_t length = 0; // 0: no such code
};

template <std::size_t Width, std::size_t N>
constexpr std::array<Entry, std::size_t{1} << Width> spread(const Code (&codes)[N])
{
    std::array<Entry, std::size_t{1} << Width> table{};
    for (const auto& code : codes)
    {
        std::size_t prefix = 0, length = 0;
        for (const char* c = code.bits; *c != '\0'; ++c)
        {
            prefix = prefix << 1 | (*c == '1' ? 1u : 0u);
            ++length;
        }
        const auto free = Width - length;
        for (std::size_t i = 0; i < std::size_t{1} << free; ++i)
            table[prefix << free | i] = {static_cast<std::int16_t>(code.value), static_cast<std::uint8_t>(length)};
    }
    return table;
}

constexpr int kSide = 16, kBlocks = 4 + 2; // a macroblock: 16 pixels a side, four blocks of luma and one of each chroma
constexpr std::size_t kTypeBits = 6;

constexpr int kEscape = 0x4000, kStuffing = 0x4001, kEnd = 0x4002;

constexpr Code kIncrementCodes[]{{"1", 1},
                                 {"011", 2},
                                 {"010", 3},
                                 {"0011", 4},
                                 {"0010", 5},
                                 {"00011", 6},
                                 {"00010", 7},
                                 {"0000111", 8},
                                 {"0000110", 9},
                                 {"00001011", 10},
                                 {"00001010", 11},
                                 {"00001001", 12},
                                 {"00001000", 13},
                                 {"00000111", 14},
                                 {"00000110", 15},
                                 {"0000010111", 16},
                                 {"0000010110", 17},
                                 {"0000010101", 18},
                                 {"0000010100", 19},
                                 {"0000010011", 20},
                                 {"0000010010", 21},
                                 {"00000100011", 22},
                                 {"00000100010", 23},
                                 {"00000100001", 24},
                                 {"00000100000", 25},
                                 {"00000011111", 26},
                                 {"00000011110", 27},
                                 {"00000011101", 28},
                                 {"00000011100", 29},
                                 {"00000011011", 30},
                                 {"00000011010", 31},
                                 {"00000011001", 32},
                                 {"00000011000", 33},
                                 {"00000001111", kStuffing},
                                 {"00000001000", kEscape}};
constexpr auto kIncrement = spread<11>(kIncrementCodes);

// What a macroblock brings with it.
enum : int
{
    kIntra = 1,
    kPattern = 2,
    kForward = 4,
    kQuant = 8
};
constexpr Code kTypeICodes[]{{"1", kIntra}, {"01", kIntra | kQuant}};
constexpr auto kTypeI = spread<kTypeBits>(kTypeICodes);
constexpr Code kTypePCodes[]{{"1", kForward | kPattern},
                             {"01", kPattern},
                             {"001", kForward},
                             {"00011", kIntra},
                             {"00010", kForward | kPattern | kQuant},
                             {"00001", kPattern | kQuant},
                             {"000001", kIntra | kQuant}};
constexpr auto kTypeP = spread<kTypeBits>(kTypePCodes);

constexpr Code kPatternCodes[]{
    {"111", 60},       {"1101", 4},       {"1100", 8},      {"1011", 16},      {"1010", 32},      {"10011", 12},
    {"10010", 48},     {"10001", 20},     {"10000", 40},    {"01111", 28},     {"01110", 44},     {"01101", 52},
    {"01100", 56},     {"01011", 1},      {"01010", 61},    {"01001", 2},      {"01000", 62},     {"001111", 24},
    {"001110", 36},    {"001101", 3},     {"001100", 63},   {"0010111", 5},    {"0010110", 9},    {"0010101", 17},
    {"0010100", 33},   {"0010011", 6},    {"0010010", 10},  {"0010001", 18},   {"0010000", 34},   {"00011111", 7},
    {"00011110", 11},  {"00011101", 19},  {"00011100", 35}, {"00011011", 13},  {"00011010", 49},  {"00011001", 21},
    {"00011000", 41},  {"00010111", 14},  {"00010110", 50}, {"00010101", 22},  {"00010100", 42},  {"00010011", 15},
    {"00010010", 51},  {"00010001", 23},  {"00010000", 43}, {"00001111", 25},  {"00001110", 37},  {"00001101", 26},
    {"00001100", 38},  {"00001011", 29},  {"00001010", 45}, {"00001001", 53},  {"00001000", 57},  {"00000111", 30},
    {"00000110", 46},  {"00000101", 54},  {"00000100", 58}, {"000000111", 31}, {"000000110", 47}, {"000000101", 55},
    {"000000100", 59}, {"000000011", 27}, {"000000010", 39}};
constexpr auto kPatternTable = spread<9>(kPatternCodes);

// The size of a motion code; its sign follows it.
constexpr Code kMotionCodes[]{{"1", 0},           {"01", 1},          {"001", 2},         {"0001", 3},
                              {"000011", 4},      {"0000101", 5},     {"0000100", 6},     {"0000011", 7},
                              {"000001011", 8},   {"000001010", 9},   {"000001001", 10},  {"0000010001", 11},
                              {"0000010000", 12}, {"0000001111", 13}, {"0000001110", 14}, {"0000001101", 15},
                              {"0000001100", 16}};
constexpr auto kMotion = spread<10>(kMotionCodes);

constexpr Code kDcLumaCodes[]{{"100", 0},  {"00", 1},    {"01", 2},     {"101", 3},    {"110", 4},
                              {"1110", 5}, {"11110", 6}, {"111110", 7}, {"1111110", 8}};
constexpr auto kDcLuma = spread<8>(kDcLumaCodes);
constexpr Code kDcChromaCodes[]{{"00", 0},    {"01", 1},     {"10", 2},      {"110", 3},     {"1110", 4},
                                {"11110", 5}, {"111110", 6}, {"1111110", 7}, {"11111110", 8}};
constexpr auto kDcChroma = spread<8>(kDcChromaCodes);

constexpr int rl(int run, int level)
{
    return run << 6 | level;
}
// The coefficients: how many zeros come before one, and its size. "11" is the first line's code after the first
// coefficient; as the first coefficient it is "1" alone, which block() sees to.
constexpr Code kShortCodes[]{
    {"10", kEnd},           {"11", rl(0, 1)},        {"011", rl(1, 1)},       {"0100", rl(0, 2)},
    {"0101", rl(2, 1)},     {"00101", rl(0, 3)},     {"00111", rl(3, 1)},     {"00110", rl(4, 1)},
    {"000110", rl(1, 2)},   {"000111", rl(5, 1)},    {"000101", rl(6, 1)},    {"000100", rl(7, 1)},
    {"0000110", rl(0, 4)},  {"0000100", rl(2, 2)},   {"0000111", rl(8, 1)},   {"0000101", rl(9, 1)},
    {"000001", kEscape},    {"00100110", rl(0, 5)},  {"00100001", rl(0, 6)},  {"00100101", rl(1, 3)},
    {"00100100", rl(3, 2)}, {"00100111", rl(10, 1)}, {"00100011", rl(11, 1)}, {"00100010", rl(12, 1)},
    {"00100000", rl(13, 1)}};
constexpr auto kShort = spread<8>(kShortCodes);
// The rarer ones all begin with six zeros, which are left out here.
constexpr Code kLongCodes[]{
    {"1010", rl(0, 7)},        {"1100", rl(1, 4)},        {"1011", rl(2, 3)},        {"1111", rl(4, 2)},
    {"1001", rl(5, 2)},        {"1110", rl(14, 1)},       {"1101", rl(15, 1)},       {"1000", rl(16, 1)},
    {"011101", rl(0, 8)},      {"011000", rl(0, 9)},      {"010011", rl(0, 10)},     {"010000", rl(0, 11)},
    {"011011", rl(1, 5)},      {"010100", rl(2, 4)},      {"011100", rl(3, 3)},      {"010010", rl(4, 3)},
    {"011110", rl(6, 2)},      {"010101", rl(7, 2)},      {"010001", rl(8, 2)},      {"011111", rl(17, 1)},
    {"011010", rl(18, 1)},     {"011001", rl(19, 1)},     {"010111", rl(20, 1)},     {"010110", rl(21, 1)},
    {"0011010", rl(0, 12)},    {"0011001", rl(0, 13)},    {"0011000", rl(0, 14)},    {"0010111", rl(0, 15)},
    {"0010110", rl(1, 6)},     {"0010101", rl(1, 7)},     {"0010100", rl(2, 5)},     {"0010011", rl(3, 4)},
    {"0010010", rl(5, 3)},     {"0010001", rl(9, 2)},     {"0010000", rl(10, 2)},    {"0011111", rl(22, 1)},
    {"0011110", rl(23, 1)},    {"0011101", rl(24, 1)},    {"0011100", rl(25, 1)},    {"0011011", rl(26, 1)},
    {"00011111", rl(0, 16)},   {"00011110", rl(0, 17)},   {"00011101", rl(0, 18)},   {"00011100", rl(0, 19)},
    {"00011011", rl(0, 20)},   {"00011010", rl(0, 21)},   {"00011001", rl(0, 22)},   {"00011000", rl(0, 23)},
    {"00010111", rl(0, 24)},   {"00010110", rl(0, 25)},   {"00010101", rl(0, 26)},   {"00010100", rl(0, 27)},
    {"00010011", rl(0, 28)},   {"00010010", rl(0, 29)},   {"00010001", rl(0, 30)},   {"00010000", rl(0, 31)},
    {"000011000", rl(0, 32)},  {"000010111", rl(0, 33)},  {"000010110", rl(0, 34)},  {"000010101", rl(0, 35)},
    {"000010100", rl(0, 36)},  {"000010011", rl(0, 37)},  {"000010010", rl(0, 38)},  {"000010001", rl(0, 39)},
    {"000010000", rl(0, 40)},  {"000011111", rl(1, 8)},   {"000011110", rl(1, 9)},   {"000011101", rl(1, 10)},
    {"000011100", rl(1, 11)},  {"000011011", rl(1, 12)},  {"000011010", rl(1, 13)},  {"000011001", rl(1, 14)},
    {"0000010011", rl(1, 15)}, {"0000010010", rl(1, 16)}, {"0000010001", rl(1, 17)}, {"0000010000", rl(1, 18)},
    {"0000010100", rl(6, 3)},  {"0000011010", rl(11, 2)}, {"0000011001", rl(12, 2)}, {"0000011000", rl(13, 2)},
    {"0000010111", rl(14, 2)}, {"0000010110", rl(15, 2)}, {"0000010101", rl(16, 2)}, {"0000011111", rl(27, 1)},
    {"0000011110", rl(28, 1)}, {"0000011101", rl(29, 1)}, {"0000011100", rl(30, 1)}, {"0000011011", rl(31, 1)}};
constexpr auto kLong = spread<10>(kLongCodes);
} // namespace

// The next bits of the data, most significant first. Past its end come zeros, and `overrun` says so.
struct VideoDecoder::Bits
{
    explicit Bits(std::span<const std::uint8_t> data) : at(data.data()), end(data.data() + data.size()) { fill(); }

    // At least 17 bits are at hand after it.
    void fill() noexcept
    {
        while (have <= kRefill)
        {
            std::uint32_t next = 0;
            if (end - at >= 2)
            {
                next = static_cast<std::uint32_t>(at[0]) << 8 | at[1];
                at += 2;
            }
            else
            {
                if (at < end)
                    next = static_cast<std::uint32_t>(*at++) << 8;
                past += kRefill;
            }
            word |= next << (kRefill - have);
            have += kRefill;
        }
    }
    std::uint32_t peek(int n) const noexcept { return word >> (32 - n); } // 1 … 17
    void skip(int n) noexcept
    {
        word <<= n;
        have -= n;
        fill();
    }
    int take(int n) noexcept
    {
        const auto v = peek(n);
        skip(n);
        return static_cast<int>(v);
    }
    // More than a whole refill of zeros beyond the end has been used: the data was cut short.
    bool overrun() const noexcept { return past - have > kRefill; }

    int code(const Entry* table, int width) noexcept // −1: no such code
    {
        const auto e = table[peek(width)];
        if (e.length == 0)
            return -1;
        skip(e.length);
        return e.value;
    }

    static constexpr int kRefill = 16; // bits
    const std::uint8_t* at;
    const std::uint8_t* end;
    std::uint32_t word = 0;
    int have = 0, past = 0;
};

void Planes::allocate(int w, int h)
{
    width = w;
    height = h;
    const auto pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    y.assign(pixels, 0);
    cb.assign(pixels / 4, 128);
    cr.assign(pixels / 4, 128);
}

VideoDecoder::VideoDecoder(int width, int height)
    : width_(width), height_(height), columns_(width / 16), macroblocks_((width / 16) * (height / 16)),
      intraMatrix_(kIntraMatrix)
{
    interMatrix_.fill(16);
}

bool VideoDecoder::decode(std::span<const std::uint8_t> data, Planes& out)
{
    const auto* previous = out_;
    out_ = nullptr; // until this picture is whole there is nothing to predict the next one from
    const auto pixels = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    if (&out == previous || out.width != width_ || out.height != height_ || out.y.size() != pixels ||
        out.cb.size() != pixels / 4 || out.cr.size() != pixels / 4)
        return false;
    bool started = false;
    bool good = true;
    for (std::size_t i = 0; good && i + 4 <= data.size();)
    {
        // The next start code: 00 00 01 and what it starts.
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
        {
            ++i;
            continue;
        }
        const int code = data[i + 3];
        i += 4;
        Bits bits(data.subspan(i));
        if (code == 0xB3)
            good = sequenceHeader(bits);
        else if (code == 0x00)
        {
            good = ! started && haveSequence_ && pictureHeader(bits) && (! predicted_ || previous != nullptr);
            started = true;
            next_ = 0;
            reference_ = previous;
            out_ = &out;
        }
        else if (code <= 0xAF)
            // A slice begins at the left of the row it names. They come in order and leave nothing out.
            good = started && (code - 1) * columns_ == next_ && slice(bits);
    }
    if (good && started && next_ == macroblocks_)
        return true;
    out_ = nullptr;
    return false;
}

bool VideoDecoder::sequenceHeader(Bits& bits)
{
    const int width = bits.take(12), height = bits.take(12);
    bits.skip(4 + 4); // the shape of a pixel and the picture rate: the film's own header says when a picture is due
    bits.skip(16);    // the bit rate (18) …
    bits.skip(2 + 1);
    bits.skip(10 + 1); // … the buffer's size and "constrained"
    for (auto* matrix : {&intraMatrix_, &interMatrix_})
        if (bits.take(1) != 0)
            for (auto& weight : *matrix)
            {
                weight = static_cast<std::uint8_t>(bits.take(8));
                if (weight == 0)
                    return false;
            }
    haveSequence_ = width == width_ && height == height_ && ! bits.overrun();
    return haveSequence_;
}

bool VideoDecoder::pictureHeader(Bits& bits)
{
    bits.skip(10); // its number in the group
    const int type = bits.take(3);
    bits.skip(16); // how full the buffer is
    if (type != 1 && type != 2)
        return false;
    predicted_ = type == 2;
    if (! predicted_)
        return true;
    fullPel_ = bits.take(1) != 0;
    const int f = bits.take(3);
    vectorBits_ = f - 1;
    return f != 0 && ! bits.overrun();
}

bool VideoDecoder::slice(Bits& bits)
{
    int scale = bits.take(5);
    while (bits.take(1) != 0)
    {
        bits.skip(8);
        if (bits.overrun())
            return false;
    }
    dc_.fill(128);
    int vx = 0, vy = 0;
    bool first = true;
    // No code begins with so many zeros: they lead the next start code, or are the end of the data.
    while (bits.peek(17) != 0)
    {
        int increment = 0;
        for (;;)
        {
            const int v = bits.code(kIncrement.data(), 11);
            if (v < 0)
                return false;
            if (v == kStuffing)
                continue;
            if (v != kEscape)
            {
                increment += v;
                break;
            }
            increment += 33;
            if (increment > macroblocks_)
                return false;
        }
        if (next_ + increment > macroblocks_ || (increment > 1 && (first || ! predicted_)))
            return false;
        first = false;
        if (increment > 1) // the ones in between are as they were
        {
            for (; increment > 1; --increment, ++next_)
                if (! predict(next_ % columns_, next_ / columns_, 0, 0))
                    return false;
            dc_.fill(128);
            vx = vy = 0;
        }
        const int column = next_ % columns_, row = next_ / columns_;
        ++next_;

        const int type = bits.code(predicted_ ? kTypeP.data() : kTypeI.data(), kTypeBits);
        if (type < 0)
            return false;
        if ((type & kQuant) != 0)
            scale = bits.take(5);
        if (scale == 0)
            return false;
        if ((type & kIntra) != 0)
        {
            vx = vy = 0;
            for (int i = 0; i < kBlocks; ++i)
                if (! intraBlock(bits, i, scale, column, row))
                    return false;
            continue;
        }
        dc_.fill(128);
        if ((type & kForward) == 0)
            vx = vy = 0;
        else if (! vectorPart(bits, vx) || ! vectorPart(bits, vy))
            return false;
        const int full = fullPel_ ? 2 : 1;
        if (! predict(column, row, vx * full, vy * full))
            return false;
        if ((type & kPattern) == 0)
            continue;
        const int pattern = bits.code(kPatternTable.data(), 9);
        if (pattern < 0)
            return false;
        for (int i = 0; i < kBlocks; ++i)
            if ((pattern & 32 >> i) != 0 && ! interBlock(bits, i, scale, column, row))
                return false;
    }
    return ! first && ! bits.overrun();
}

// One side of a motion vector, in half pixels, coded as the step from the one before.
bool VideoDecoder::vectorPart(Bits& bits, int& value) const
{
    const int size = bits.code(kMotion.data(), 10);
    if (size < 0)
        return false;
    if (size == 0)
        return true;
    const bool negative = bits.take(1) != 0;
    int step = size;
    if (vectorBits_ > 0)
        step = ((size - 1) << vectorBits_) + bits.take(vectorBits_) + 1;
    value += negative ? -step : step;
    const int range = 16 << vectorBits_;
    if (value >= range)
        value -= 2 * range;
    else if (value < -range)
        value += 2 * range;
    return true;
}

// Fills a macroblock from the picture before, moved by (vx, vy) half pixels.
bool VideoDecoder::predict(int column, int row, int vx, int vy)
{
    const int x = column * 32 + vx, y = row * 32 + vy; // in half pixels
    if (x < 0 || y < 0 || x > (width_ - 16) * 2 || y > (height_ - 16) * 2)
        return false;
    const auto stride = static_cast<std::size_t>(width_), half = stride / 2;
    base::simd::copySquare<kSide>(
        out_->y.data() + static_cast<std::size_t>(row) * 16 * stride + static_cast<std::size_t>(column) * 16,
        reference_->y.data() + static_cast<std::size_t>(y >> 1) * stride + static_cast<std::size_t>(x >> 1), stride,
        (x & 1) != 0, (y & 1) != 0);
    // Chroma has half the size: half the vector, its odd half pixel dropped towards zero.
    const int cx = column * 16 + vx / 2, cy = row * 16 + vy / 2;
    const auto to = static_cast<std::size_t>(row) * 8 * half + static_cast<std::size_t>(column) * 8;
    const auto from = static_cast<std::size_t>(cy >> 1) * half + static_cast<std::size_t>(cx >> 1);
    base::simd::copySquare<8>(out_->cb.data() + to, reference_->cb.data() + from, half, (cx & 1) != 0, (cy & 1) != 0);
    base::simd::copySquare<8>(out_->cr.data() + to, reference_->cr.data() + from, half, (cx & 1) != 0, (cy & 1) != 0);
    return true;
}

namespace
{
struct Square
{
    std::uint8_t* at;
    std::size_t stride;
};

// Where block `index` of a macroblock goes: four of luma, then one of each chroma.
Square squareOf(Planes& p, int index, int column, int row) noexcept
{
    const auto stride = static_cast<std::size_t>(p.width);
    const auto x = static_cast<std::size_t>(column), y = static_cast<std::size_t>(row);
    if (index < 4)
        return {p.y.data() + (y * 16 + (index >= 2 ? 8u : 0u)) * stride + x * 16 + ((index & 1) != 0 ? 8u : 0u),
                stride};
    return {(index == 4 ? p.cb : p.cr).data() + y * 8 * (stride / 2) + x * 8, stride / 2};
}

// What the standard does to every coefficient but the first of an intra block: made odd, and kept in twelve bits.
int madeOdd(int size) noexcept
{
    return size == 0 ? 0 : std::min((size - 1) | 1, 2047);
}
} // namespace

// Reads the coefficients from place `at` of the zigzag to the end of the block.
struct Filled
{
    int last;  // the last place filled, −1 on an error
    int where; // all places together, bit by bit
};
template <typename Bits, typename Scale>
static Filled readCoefficients(Bits& bits, base::simd::VideoBlock& to, int at, const Scale& scale) noexcept
{
    constexpr Filled kBad{-1, 0};
    int where = 0;
    for (;; ++at)
    {
        // A code and its sign have 17 bits at most, and so many are always at hand.
        const auto word = bits.word;
        const bool isShort = word >= 0x0400u << 16;
        const auto e = isShort ? kShort[word >> 24] : kLong[word >> 16];
        const int length = isShort ? e.length : e.length + 6;
        if (e.length == 0 || e.value < 0)
            return kBad;
        int level = 0;
        bool negative = false;
        if (e.value < kEscape)
        {
            at += e.value >> 6;
            level = e.value & 63;
            negative = (word << length & 0x80000000u) != 0;
            bits.skip(length + 1);
        }
        else
        {
            bits.skip(length);
            if (e.value == kEnd)
                return {at - 1, where};
            at += bits.take(6);
            level = bits.take(8);
            if (level == 0)
                level = bits.take(8);
            else if (level == 128)
                level = bits.take(8) - 256;
            else if (level > 128)
                level -= 256;
            negative = level < 0;
            level = std::abs(level);
            if (level == 0)
                return kBad;
        }
        if (at > 63)
            return kBad;
        const int value = scale(level, at);
        const auto place = kPlaces[static_cast<std::size_t>(at)];
        where |= place;
        to[place] = static_cast<std::int16_t>(negative ? -value : value);
    }
}

// Nothing in the last four columns or rows.
static bool isFew(int where) noexcept
{
    return (where & (4 << 3 | 4)) == 0;
}

bool VideoDecoder::intraBlock(Bits& bits, int index, int scale, int column, int row)
{
    const int size = index < 4 ? bits.code(kDcLuma.data(), 8) : bits.code(kDcChroma.data(), 8);
    if (size < 0)
        return false;
    auto& dc = dc_[index < 4 ? 0u : static_cast<std::size_t>(index - 3)];
    if (size > 0)
    {
        const int v = bits.take(size);
        dc += v >= 1 << (size - 1) ? v : v - (1 << size) + 1;
    }
    if (dc < 0 || dc > 255)
        return false;
    coefficients_[0] = static_cast<std::int16_t>(dc * 8);
    const auto [last, where] =
        readCoefficients(bits, coefficients_, 1, [this, scale](int level, int at)
                         { return madeOdd(2 * level * scale * intraMatrix_[static_cast<std::size_t>(at)] >> 4); });
    const auto square = squareOf(*out_, index, column, row);
    if (last > 0)
    {
        base::simd::inverseTransform(coefficients_, isFew(where));
        base::simd::putBlock(square.at, square.stride, coefficients_);
    }
    else if (last == 0)
        for (std::size_t y = 0; y < 8; ++y)
            std::memset(square.at + y * square.stride, dc, 8);
    coefficients_.fill(0);
    return last >= 0;
}

bool VideoDecoder::interBlock(Bits& bits, int index, int scale, int column, int row)
{
    const auto scaled = [this, scale](int level, int at)
    { return madeOdd((2 * level + 1) * scale * interMatrix_[static_cast<std::size_t>(at)] >> 4); };
    // A block that is coded has a coefficient. When the first is a one right at the start its code is one bit shorter.
    int at = 0;
    if (bits.peek(1) != 0)
    {
        bits.skip(1);
        const int value = scaled(1, 0);
        coefficients_[0] = static_cast<std::int16_t>(bits.take(1) != 0 ? -value : value);
        at = 1;
    }
    const auto [last, where] = readCoefficients(bits, coefficients_, at, scaled);
    const auto square = squareOf(*out_, index, column, row);
    if (last > 0)
    {
        base::simd::inverseTransform(coefficients_, isFew(where));
        base::simd::addBlock(square.at, square.stride, coefficients_);
    }
    else if (last == 0)
        base::simd::addToBlock(square.at, square.stride, (coefficients_[0] + 4) >> 3);
    coefficients_.fill(0);
    return last >= 0;
}
} // namespace gui::film
