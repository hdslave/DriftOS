// The song running through the playhead (gui/screens/trackmenu/DeckPicture): a picture that was moved, jumped and
// filled in on the way is the same as one painted at once, only what changed is uploaded, and it moves evenly although
// the place is told in blocks.
#include "gui/screens/trackmenu/DeckPicture.h"

#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <random>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using gui::screens::DeckPicture;
using gui::screens::DeckView;

namespace
{
constexpr DeckPicture::Inks kInks {0xFF000000u, 0xFF0000FFu, 0xFF00FF00u, 0xFFFFFFFFu};
constexpr int kNear = 96, kWidth = 756, kPlayhead = kWidth / 2;

struct Song
{
    explicit Song(std::int64_t n) : words(std::make_unique<DeckView::Wave::Word[]>(static_cast<std::size_t>(n))), count(n)
    {
        view.state = DeckView::State::Ready;
        view.wave = {words.get(), whole, n, 0, 120.0};
        view.length = static_cast<double>(n) / 120.0;
    }
    void know(std::int64_t i)
    {
        words[static_cast<std::size_t>(i)] = 0x01000000u | static_cast<std::uint32_t>(i * 7919) % 0xFFFFFFu;
        ++view.wave.known;
    }
    std::unique_ptr<DeckView::Wave::Word[]> words;
    DeckView::Wave::Word whole[DeckView::Wave::kWhole] {};
    std::int64_t count;
    DeckView view;
};

struct Frame
{
    gui::TextMeasure measure = [](gui::TextStyleId, std::string_view) { return 0.0f; };
    gui::FocusState focus;
    gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
};

// As it is shown: the part around the playhead is a ring.
std::uint32_t at(const DeckPicture& p, int x, int y)
{
    const auto& image = p.near();
    return image.pixels[y * image.stride + (x + image.turn) % (image.width - 1)];
}
bool same(const DeckPicture& a, const DeckPicture& b)
{
    for (int y = 0; y < kNear; ++y)
        for (int x = 0; x < kWidth; ++x)
            if (at(a, x, y) != at(b, x, y))
                return false;
    return std::equal(a.whole().pixels, a.whole().pixels + static_cast<std::ptrdiff_t>(kWidth) * DeckPicture::kWhole,
                      b.whole().pixels);
}
// What a renderer has that follows the serials and uploads only what is said to have changed.
struct Kept
{
    std::vector<std::uint32_t> pixels;
    std::uint64_t serial = 0;
    std::size_t uploaded = 0; // pixels, the last time
    void follow(const gui::Image& image)
    {
        uploaded = 0;
        if (serial == image.serial)
            return;
        const gui::ImageRect all {0, 0, image.width, image.height};
        const bool parts = serial + 1 == image.serial && ! image.dirty.empty();
        pixels.resize(static_cast<std::size_t>(image.stride) * image.height);
        for (const auto& r : parts ? image.dirty : std::span(&all, 1))
        {
            REQUIRE(r.x + r.w <= image.width);
            for (int y = r.y; y < r.y + r.h; ++y)
                std::copy_n(image.pixels + y * image.stride + r.x, r.w, pixels.data() + y * image.stride + r.x);
            uploaded += static_cast<std::size_t>(r.w) * r.h;
        }
        serial = image.serial;
    }
    bool holds(const gui::Image& image) const { return std::equal(pixels.begin(), pixels.end(), image.pixels); }
};
} // namespace

TEST_CASE("deck picture: moved, jumped and filled in on the way it is the picture painted at once", "[gui][deck]")
{
    std::mt19937 random(4);
    Song song(6000);
    Frame f;
    DeckPicture picture(kWidth, kNear);
    Kept near, whole;
    std::int64_t learned = 0;
    double seconds = 0;
    for (int i = 0; i < 400; ++i)
    {
        const auto kind = random() % 8;
        seconds = kind == 0   ? static_cast<double>(random() % 5200) / 100.0
                  : kind == 1 ? std::max(0.0, seconds - static_cast<double>(random() % 300) / 100.0)
                              : seconds + static_cast<double>(random() % 12) / 100.0;
        song.view.seconds = std::min(seconds, song.view.length);
        for (int k = 0; k < 20 && learned < song.count; ++k)
            song.know(learned++ * 4001 % song.count); // here and there
        for (auto& word : song.whole) // it changes with the columns, never without them
            if (learned < song.count && random() % 16 == 0)
                word = 0x01000000u | static_cast<std::uint32_t>(random()) >> 8;
        f.ctx.nowMs += 300;
        picture.update(song.view, f.ctx, kInks);
        DeckPicture fresh(kWidth, kNear);
        fresh.update(song.view, f.ctx, kInks);
        CAPTURE(i, song.view.seconds);
        REQUIRE(same(picture, fresh));
        near.follow(picture.near());
        whole.follow(picture.whole());
        REQUIRE(near.holds(picture.near()));
        REQUIRE(whole.holds(picture.whole()));
    }
    CHECK(learned == song.count);
}

TEST_CASE("deck picture: another song in the same place is drawn whole", "[gui][deck]")
{
    // Both known to the end and as long: only the song itself is another one, as from one track to the next.
    Song one(3000), two(3000);
    for (std::int64_t i = 0; i < one.count; ++i)
    {
        one.know(i);
        two.words[static_cast<std::size_t>(i)] = 0x01000040u;
        ++two.view.wave.known;
    }
    for (auto& word : two.whole)
        word = 0x01000080u;
    Frame f;
    DeckPicture picture(kWidth, kNear), fresh(kWidth, kNear);
    one.view.seconds = two.view.seconds = 7;
    picture.update(one.view, f.ctx, kInks);
    CHECK_FALSE(picture.dirty(one.view, f.ctx.nowMs));
    CHECK(picture.dirty(two.view, f.ctx.nowMs));
    f.ctx.nowMs += 16;
    picture.update(two.view, f.ctx, kInks);
    fresh.update(two.view, f.ctx, kInks);
    CHECK(same(picture, fresh));
}

TEST_CASE("deck picture: before the song and after it there is only the ground", "[gui][deck]")
{
    Song song(3000);
    for (std::int64_t i = 0; i < song.count; ++i)
        song.words[static_cast<std::size_t>(i)] = 0x01000040u;
    Frame f;
    DeckPicture picture(kWidth, kNear);
    picture.update(song.view, f.ctx, kInks);
    const int middle = kNear / 2;
    CHECK(at(picture, kPlayhead - 1, middle) == kInks.ground);
    CHECK(at(picture, kPlayhead, middle) == kInks.low);
    song.view.seconds = song.view.length;
    picture.update(song.view, f.ctx, kInks);
    CHECK(at(picture, kPlayhead - 1, middle) == kInks.low);
    CHECK(at(picture, kPlayhead, middle) == kInks.ground);
}

TEST_CASE("deck picture: the highs lie in front of the mids, and those in front of the lows", "[gui][deck]")
{
    Song song(3000);
    Frame f;
    song.words[0] = 0x012060FFu;  // high under mid under low
    song.words[1] = 0x0120FF60u;  // the mids are the tallest and hide the lows
    song.words[2] = 0x01000000u;  // silence
    DeckPicture picture(kWidth, kNear);
    picture.update(song.view, f.ctx, kInks);
    const int x = kPlayhead, middle = kNear / 2;
    CHECK(at(picture, x, middle) == kInks.high);
    CHECK(at(picture, x, 0) == kInks.low);
    CHECK(at(picture, x, kNear - 1) == kInks.low);
    CHECK(at(picture, x + 1, middle) == kInks.high);
    CHECK(at(picture, x + 1, 10) == kInks.mid); // the lows' own height
    CHECK(at(picture, x + 1, 0) == kInks.ground);
    CHECK(at(picture, x + 2, middle) == kInks.low); // a thin line
    CHECK(at(picture, x + 2, middle + 1) == kInks.ground);
}

TEST_CASE("deck picture: a frame uploads the columns that came in, or nothing", "[gui][deck]")
{
    Song song(3000);
    Frame f;
    DeckPicture picture(kWidth, kNear);
    Kept near, whole;
    const auto update = [&](double ms) {
        f.ctx.nowMs += ms;
        picture.update(song.view, f.ctx, kInks);
        near.follow(picture.near());
        whole.follow(picture.whole());
    };
    for (std::int64_t i = 0; i < song.count; ++i)
        song.know(i);
    update(16);
    CHECK(near.uploaded == static_cast<std::size_t>(kWidth + 2) * kNear);
    CHECK(whole.uploaded == static_cast<std::size_t>(kWidth) * DeckPicture::kWhole);
    update(16);
    CHECK(near.uploaded == 0);
    CHECK(whole.uploaded == 0);
    CHECK_FALSE(picture.dirty(song.view, f.ctx.nowMs));

    song.view.seconds = 4; // 480 columns on: every one after it is new
    update(16);
    for (int i = 1; i <= 100; ++i) // on by two and three, over the ring's end too, with a jump of 12 between
    {
        song.view.seconds += (i == 50 ? 12 : 2 + i % 2) / 120.0;
        update(16);
        CAPTURE(i);
        CHECK(near.uploaded > 0);
        CHECK(near.uploaded <= static_cast<std::size_t>(i == 50 ? 13 : 4) * kNear);
        CHECK(whole.uploaded == 0);
    }

    ++song.view.wave.known; // (the last look at that was long ago)
    CHECK(picture.dirty(song.view, f.ctx.nowMs));
    update(16);
    const auto column = static_cast<std::int64_t>(std::floor(song.view.seconds * 120.0));
    song.words[static_cast<std::size_t>(column)] = 0x017F7F7Fu; // the one under the playhead becomes known
    ++song.view.wave.known;
    CHECK_FALSE(picture.dirty(song.view, f.ctx.nowMs)); // four times a second are enough
    song.whole[3] = 0x01404040u;
    CHECK(picture.dirty(song.view, f.ctx.nowMs + 260));
    update(260);
    CHECK(near.uploaded == static_cast<std::size_t>(kNear));
    CHECK(at(picture, kPlayhead, kNear / 2) == kInks.high);
    CHECK(whole.uploaded == static_cast<std::size_t>(kWidth) * DeckPicture::kWhole);
    CHECK_FALSE(picture.dirty(song.view, f.ctx.nowMs));
    CHECK(near.holds(picture.near()));

    DeckPicture other(kWidth, kNear); // two pictures never have the same serial
    other.update(song.view, f.ctx, kInks);
    CHECK(other.near().serial >> 32 != picture.near().serial >> 32);
    CHECK(other.near().serial >> 32 != other.whole().serial >> 32);
}

TEST_CASE("deck picture: it moves evenly although the place is told in blocks of sound", "[gui][deck]")
{
    // Every 64th column is tall: where the next one is from the left edge tells how far the picture went.
    const double perSecond = 44100.0 / 368.0, refresh = 1000.0 / 60.0;
    const auto [tempo, block] = GENERATE(std::pair {0.0, 256}, std::pair {0.0, 1024}, std::pair {3.0, 256}, std::pair {-8.0, 1024});
    CAPTURE(tempo, block);
    Song song(20000);
    song.view.wave.perSecond = perSecond;
    song.view.speed = 1 + tempo / 100;
    for (std::int64_t i = 0; i < song.count; ++i)
        song.words[static_cast<std::size_t>(i)] = i % 64 == 0 ? 0x010000FFu : 0x01000000u;
    Frame f;
    DeckPicture picture(kWidth, kNear);
    song.view.playing = true;
    const auto mark = [&] { // how far the next tall column is from the left edge
        for (int x = 0; x < 64; ++x)
            if (at(picture, x, 0) == kInks.low)
                return x;
        return -1;
    };
    int last = -1, uneven = 0, frames = 0;
    double lastPhase = 0, worst = 0;
    const double speed = perSecond * (1 + tempo / 100) * refresh / 1000;
    for (int i = 0; i < 1500; ++i)
    {
        const double ms = 5000 + i * refresh, played = (ms - 4000) * 0.001 * 44100 * (1 + tempo / 100);
        song.view.seconds = std::floor(played / block) * block / 44100;
        f.ctx.nowMs = ms + (i % 3) * 1.7; // when the frame began: never quite evenly
        f.ctx.refreshMs = ms;
        picture.update(song.view, f.ctx, kInks);
        const int now = mark();
        if (i > 120)
        {
            REQUIRE(now >= 0);
            // A one-column peak shares its brightness between two pixels. Follow the centre of that
            // pair, including the fraction that actually reaches the renderer.
            const double phase = picture.near().offset();
            const double step = ((last - now) % 64 + 64) % 64 + phase - lastPhase;
            ++frames;
            uneven += std::abs(step - speed) >= 0.06 ? 1 : 0;
            const auto told = static_cast<std::int64_t>(std::floor(song.view.seconds * perSecond)) - kPlayhead;
            const int should = static_cast<int>(((-told) % 64 + 64) % 64);
            const int off = ((now - should) % 64 + 96) % 64 - 32;
            worst = std::max(worst, std::abs(static_cast<double>(off)));
        }
        last = now;
        lastPhase = picture.near().offset();
    }
    CHECK(frames > 1000);
    CHECK(uneven == 0);
    CHECK(worst <= 4); // and it stays with the song
}

TEST_CASE("deck picture: under a hand it is where the hand is, also while the song runs", "[gui][deck]")
{
    Song song(3000);
    for (std::int64_t i = 0; i < song.count; ++i)
        song.words[static_cast<std::size_t>(i)] = i == 600 ? 0x010000FFu : 0x01000000u;
    Frame f;
    DeckPicture picture(kWidth, kNear);
    song.view.playing = true;
    song.view.seconds = 5.0;
    for (int i = 0; i < 30; ++i)
    {
        f.ctx.nowMs += 16;
        picture.update(song.view, f.ctx, kInks);
    }
    song.view.held = true;
    for (const double at_ : {5.0, 4.9, 5.2, 5.1})
    {
        song.view.seconds = at_;
        CHECK((at_ == 5.0 || picture.dirty(song.view, f.ctx.nowMs)));
        f.ctx.nowMs += 16;
        picture.update(song.view, f.ctx, kInks);
        const auto x = picture.pixelOf(5.0 + 1e-6);
        CHECK(x == kPlayhead + 600 - static_cast<int>(std::floor(at_ * 120.0)));
        CHECK(at(picture, static_cast<int>(x), 0) == kInks.low);
        CHECK_FALSE(picture.dirty(song.view, f.ctx.nowMs)); // a hand that rests
    }
}

TEST_CASE("deck picture: a narrower one shows the whole song too", "[gui][deck]")
{
    Song song(3000);
    song.whole[700] = 0x010000FFu; // one tall column
    Frame f;
    DeckPicture picture(536, 60);
    CHECK(picture.near().width == 536 + 2);
    CHECK(picture.near().height == 60);
    picture.update(song.view, f.ctx, kInks);
    const auto* row = picture.whole().pixels;
    int tall = 0, where = -1;
    for (int x = 0; x < 536; ++x)
        if (row[x] == kInks.low)
            ++tall, where = x;
    CHECK(tall >= 1);
    CHECK(tall <= 2);
    CHECK(std::abs(where - 700 * 536 / 756) <= 1);
}

TEST_CASE("deck picture: uniform scrolling between audio blocks at different refresh rates", "[gui][deck]")
{
    const auto [rate, columns] = GENERATE(std::pair {44100, 368}, std::pair {48000, 400});
    const double hz = GENERATE(50.0, 59.5, 60.0, 75.0);
    Song song(10000);
    for (int i = 0; i < song.count; ++i)
        song.know(i);
    auto& v = song.view;
    v.playing = true;
    v.wave.perSecond = static_cast<double>(rate) / columns;
    Frame f;
    DeckPicture picture(784, 98);
    double previous = 0, worst = 0;
    int hitches = 0, most = 0;
    for (int i = 0; i < 2400; ++i)
    {
        const double seconds = 5 + i / hz;
        v.seconds = std::floor(seconds * rate / 256) * 256 / rate;
        f.ctx.refreshMs = seconds * 1000;
        f.ctx.nowMs = f.ctx.refreshMs + (i % 3) * 1.7;
        picture.update(v, f.ctx, kInks);
        const auto& image = picture.near();
        const double position = picture.playhead() - picture.pixelOf(0);
        if (i > 120)
        {
            const double error = std::abs(position - previous - v.wave.perSecond / hz);
            worst = std::max(worst, error);
            hitches += error > 0.25;
            const int ring = image.width - 1;
            const int first = static_cast<int>(std::floor(position)) - picture.playhead();
            REQUIRE(image.turn == first % ring);
            REQUIRE(position == std::floor(position) + static_cast<double>(image.offset()));
            int uploaded = 0;
            for (const auto& rect : image.dirty)
                uploaded += rect.w;
            most = std::max(most, uploaded);
        }
        previous = position;
    }
    CAPTURE(rate, hz, worst, hitches, most);
    CHECK(hitches == 0);
    CHECK(worst < 0.04);
    CHECK(most <= 4); // three incoming columns and a possible seam copy
}

TEST_CASE("deck picture: stop, wait, short loops and a different song reset the moving picture", "[gui][deck]")
{
    Song song(3000), other(3000);
    Frame f;
    DeckPicture picture(kWidth, kNear);
    const auto draw = [&](DeckView& v, double seconds, double elapsed = 16.0) {
        f.ctx.refreshMs += elapsed;
        f.ctx.nowMs = f.ctx.refreshMs;
        v.seconds = seconds;
        picture.update(v, f.ctx, kInks);
        return picture.playhead() - picture.pixelOf(0);
    };
    auto& v = song.view;
    other.view.playing = v.playing = true;
    CHECK(draw(v, 5.125) == 615);
    const double moved = draw(v, 5.14);
    CHECK(draw(v, 5.145, 0) == moved);
    v.loop.active = true;
    CHECK(draw(v, 5.1) == 612);
    CHECK(draw(other.view, 5.125) == 615);
    CHECK(draw(other.view, 6.125, 350) == 735);
    other.view.waiting = true;
    CHECK(draw(other.view, 6.13) == 735);
    CHECK_FALSE(picture.dirty(other.view, f.ctx.nowMs));
    other.view.waiting = false;
    CHECK(draw(other.view, 6.1875) == 742.5);
    other.view.playing = false;
    CHECK(picture.dirty(other.view, f.ctx.nowMs));
    CHECK(draw(other.view, 6.1875) == 742);
    CHECK_FALSE(picture.dirty(other.view, f.ctx.nowMs));
}

TEST_CASE("deck picture: a missing peak at the seam fills before the next progress count", "[gui][deck]")
{
    Song song(32);
    for (int i = 1; i <= 8; ++i)
        song.know(i);
    song.view.seconds = 4.25 / song.view.wave.perSecond; // the gap is at column zero and its copy
    Frame f;
    DeckPicture picture(8, 8);
    Kept kept;
    const auto draw = [&](DeckPicture::Inks inks) {
        picture.update(song.view, f.ctx, inks);
        kept.follow(picture.near());
        REQUIRE(kept.holds(picture.near()));
    };
    draw(kInks);
    auto inks = kInks;
    inks.low = 0xFF123456u;
    draw(inks);
    REQUIRE(at(picture, 0, 0) == inks.ground);
    // The decoder publishes the peak before incrementing the count read by the view.
    song.words[0] = 0x010000FFu;
    draw(inks);
    CHECK(at(picture, 0, 0) == inks.low);
    CHECK(picture.near().pixels[9] == inks.low);
    CHECK(kept.uploaded == 2 * 8);
    draw(inks);
    CHECK(kept.uploaded == 0);
}

TEST_CASE("deck picture: wave grid preserves transients and phase across tempos, jumps and zoom", "[gui][deck]")
{
    Frame f;
    Song slow(1800), fast(1800);
    DeckPicture a(400, 50, false), b(400, 50, false);
    slow.view.beat = 0.625;
    fast.view.beat = 0.4;
    for (const int span : {4, 8, 16})
    {
        for (const double phase : {5.25, 6.5, 12.75, 0.0})
        {
            slow.view.seconds = phase * slow.view.beat;
            fast.view.seconds = phase * fast.view.beat;
            a.update(slow.view, f.ctx, kInks, span);
            b.update(fast.view, f.ctx, kInks, span);
            const auto next = std::ceil(phase);
            const auto x = a.pixelOf(next * slow.view.beat);
            CHECK(std::abs(x - b.pixelOf(next * fast.view.beat)) <= 1);
            CHECK(std::abs(x - 200 - (next - phase) * 400 / span) <= 1);
            CHECK(a.pixelOf((next + 1) * slow.view.beat) == x + 400 / span);
        }
    }
    slow.words[2] = 0x010000FFu;
    a.update(slow.view, f.ctx, kInks, 16);
    CHECK(at(a, 200, 0) == kInks.low); // the third column in the pixel, first two still unknown
    CHECK(at(a, 199, 25) == kInks.ground);
    slow.view.beat = 0;
    a.update(slow.view, f.ctx, kInks, 8);
    CHECK(a.pixelsPerSecond() == slow.view.wave.perSecond);
    CHECK(at(a, 202, 0) == kInks.low);
}

TEST_CASE("deck picture: wave grid: a partial peak group and a zoom change both refresh the ring", "[gui][deck][driftmix]")
{
    Frame f;
    Song song(2400);
    auto& v = song.view;
    v.beat = 0.5;
    v.seconds = 5;
    DeckPicture picture(400, 50, false);
    for (int i = 0; i < song.count; ++i)
        if (i != 601)
            song.words[static_cast<std::size_t>(i)] = 0x01000000u;
    v.wave.known = song.count - 1;
    picture.update(v, f.ctx, kInks, 16);
    CHECK(at(picture, 200, 0) == kInks.ground);
    song.words[601] = 0x010000FFu; // late peak in a non-empty group, just before publishing the count
    picture.update(v, f.ctx, kInks, 16);
    CHECK(at(picture, 200, 0) == kInks.low);
    ++v.wave.known;
    v.playing = true;
    for (const int beats : {16, 8, 4, 16})
    {
        f.ctx.refreshMs += 16;
        picture.update(v, f.ctx, kInks, beats);
        DeckPicture fresh(400, 50, false);
        fresh.update(v, f.ctx, kInks, beats);
        const auto& image = picture.near();
        CHECK(std::equal(image.pixels, image.pixels + image.stride * image.height, fresh.near().pixels));
        CHECK(image.turn == fresh.near().turn);
        CHECK(image.phase == fresh.near().phase);
    }
}
