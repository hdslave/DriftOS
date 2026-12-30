#include "services/decks/SongBeats.h"

#include "base/simd/F32x4.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstring>
#include <numbers>
#include <utility>

namespace services::decks
{
namespace
{
using base::simd::F32x4;

constexpr std::array<float, 3> kWeight {1.0f, 0.7f, 0.5f}; // of the bands' rises, for the tempo
constexpr double kUsualBpm = 126.0, kOctaves = 0.9; // the usual tempo and how far from it one may well be
constexpr double kPull = 0.15; // of the usual tempo
constexpr float kLeastRepeat = 0.02f, kChance = 1.2f; // what repeats by chance gets less with the root of the columns
constexpr double kLeastSteady = 0.4, kBySteady = 1.35, kSteady = 0.97; // … and so does how steady it is, with the parts
constexpr double kStrong = 0.4; // of the strongest part of the spectrum: one that may tell how steady the song is
constexpr double kMeant = 0.03; // beats off a whole number of BPM over all that was heard
constexpr double kStay = 1.3; // how much better another tempo than the last answer's has to repeat
constexpr double kRange = 0.012; // how far from coarse()'s tempo the exact one may be
constexpr double kSame = 0.004; // nearer than this the last sums do
constexpr std::array<int, 3> kTurns {1, 2, 4}; // a beat, of the spectrum's parts
constexpr float kCode = 1.0f / (255.0f * 255.0f);

// What else may be the beat when one length repeats well, in lengths of that.
constexpr std::array<double, 7> kMultiples {1.0, 0.5, 2.0, 2.0 / 3.0, 1.5, 0.75, 4.0 / 3.0};
// What a bar sounds like, sixteenth by sixteenth: how much hits in the lows, the mids and the highs, and ones with both
// lows and a click, speak for its place. A kick begins it, claps and snares are on two and four, and what the kick adds
// it likes to put halfway to four. Fitted to made-up songs of 31 styles, and as good on styles it was not fitted to.
constexpr std::array<std::array<std::int8_t, 4>, 16> kBarOf {{
    // clang-format off
    {11, 12, -1, 7},  {1, -2, -6, -1}, {0, -2, 1, 0}, {-4, 3, 7, -1},
    {-4, 0, 9, 1},    {-4, -1, -2, -2}, {-1, 2, 4, 0}, {8, 0, -3, 4},
    {1, 1, 4, 3},     {-2, 0, 1, -1},  {6, 1, 2, 4},  {2, 0, -3, 2},
    {-3, 0, 10, 3},   {-4, 2, 4, -2},  {3, -2, 3, 3}, {-2, 0, 6, -1},
    // clang-format on
}};
// … and in the same measure: that a part of the song begins there, that its beat does, that the last answer said so.
constexpr float kPartBegins = 45.0f, kBeatBegins = 12.0f, kSaidSo = 5.0f;

std::uint8_t code(float v) noexcept
{
    return static_cast<std::uint8_t>(std::min(255.0f, std::sqrt(std::max(0.0f, v)) * 255.0f + 0.5f));
}
std::size_t index(int v) noexcept { return static_cast<std::size_t>(v); }

// Four sums of squares of codes: whole numbers, exact for any song there is room for.
struct Squares
{
#if APP_SIMD_NEON
    uint32x4_t v = vdupq_n_u32(0);
    static Squares load(const std::uint32_t* p) noexcept { return {vld1q_u32(p)}; }
    void store(std::uint32_t* p) const noexcept { vst1q_u32(p, v); }
    APP_ALWAYS_INLINE void add(const std::uint8_t* codes) noexcept
    {
        std::uint32_t all;
        std::memcpy(&all, codes, sizeof all);
        const auto c = vreinterpret_u8_u32(vdup_n_u32(all));
        v = vaddw_u16(v, vget_low_u16(vmull_u8(c, c)));
    }
#else
    std::array<std::uint32_t, 4> v {};
    static Squares load(const std::uint32_t* p) noexcept
    {
        Squares s;
        std::memcpy(s.v.data(), p, sizeof s.v);
        return s;
    }
    void store(std::uint32_t* p) const noexcept { std::memcpy(p, v.data(), sizeof v); }
    void add(const std::uint8_t* codes) noexcept
    {
        for (std::size_t i = 0; i < 4; ++i)
            v[i] += std::uint32_t {codes[i]} * codes[i];
    }
#endif
    std::array<float, 4> values(float scale) const noexcept
    {
        std::array<std::uint32_t, 4> whole;
        store(whole.data());
        std::array<float, 4> out;
        for (std::size_t i = 0; i < 4; ++i)
            out[i] = static_cast<float>(whole[i]) * scale;
        return out;
    }
};
} // namespace

SongBeats::SongBeats(dsp::SongGrid& grid, std::int64_t columns, std::int64_t framesPerColumn, double sampleRate)
    : grid_(grid), framesPerColumn_(framesPerColumn), perSecond_(sampleRate / static_cast<double>(framesPerColumn))
{
    most_ = static_cast<std::size_t>(
        std::clamp(static_cast<double>(columns), 0.0, std::ceil(kMostSeconds * perSecond_)));
    columns_.reserve(most_);
    beats_.reserve(static_cast<std::size_t>(static_cast<double>(most_) / perSecond_ * kMaxBpm / 60.0) + 8);
    next_ = static_cast<std::size_t>(kFirstSeconds * perSecond_);
    firstLag_ = std::clamp(static_cast<int>(60.0 * perSecond_ / kMaxBpm) - 2, 0, kLags) & ~3;
    lastLag_ = std::min(kLags, (static_cast<int>(4 * 60.0 * perSecond_ / kMinBpm) + 4 + 3) & ~3);
}

void SongBeats::add(const Levels& column) noexcept
{
    if (over_)
        return;
    if (columns_.size() >= most_)
        return finish();
    // One damaged frame may be louder than all the song.
    const std::array<float, 3> now {std::min(1.0f, column.low), std::min(1.0f, column.mid), std::min(1.0f, column.high)};
    // A twentieth of the level before is a held note's ripple, not a hit.
    const float ripple = 0.05f * (last_[0] + last_[1] + last_[2]);
    Column c;
    float rise = 0;
    for (std::size_t b = 0; b < now.size(); ++b)
    {
        const float up = columns_.empty() ? 0.0f : std::max(0.0f, now[b] - last_[b] - ripple);
        c.rise.v[b] = code(up);
        c.level.v[b] = code(now[b]);
        rise += kWeight[b] * up;
    }
    last_ = now;
    columns_.push_back(c); // rt-ok: reserved; not the audio thread
    mean_ += (rise - mean_) * 0.004f; // over about two seconds
    at_ = at_ == 0 ? kLags - 1 : at_ - 1;
    const float x = rise - mean_;
    past_[index(at_)] = past_[index(at_ + kLags)] = x;
    energy_ += x * x;
    const float* past = past_.data() + at_;
    const auto all = F32x4::splat(x);
    for (int lag = firstLag_; lag < lastLag_; lag += 4)
        (F32x4::load(repeats_.data() + lag) + all * F32x4::load(past + lag)).store(repeats_.data() + lag);
    if (columns_.size() >= next_)
    {
        // Keep quick updates through the intro. With an established pulse, revisit the
        // longer history less often. The final scan still sees every column.
        const bool established = latest_ > 0 && static_cast<double>(columns_.size()) >= 60.0 * perSecond_;
        next_ = columns_.size() + columns_.size() / (established ? 2 : 3);
        // finish() gives the final estimate. Avoid a second, nearly identical scan just before it.
        if (next_ < most_ && most_ - next_ < next_ / 12)
            next_ = most_;
        if (columns_.size() != most_)
            answer();
    }
}

void SongBeats::finish() noexcept
{
    if (! over_ && static_cast<double>(columns_.size()) >= 0.5 * kFirstSeconds * perSecond_)
        answer();
    over_ = true;
}

void SongBeats::release() noexcept
{
    over_ = true;
    std::vector<Column>().swap(columns_);
    std::vector<Beat>().swap(beats_);
}

void SongBeats::answer() noexcept
{
    dsp::BeatGrid grid;
    const double shortest = 60.0 * perSecond_ / kMaxBpm, longest = 60.0 * perSecond_ / kMinBpm;
    if (const double about = coarse(shortest, longest); about > 0)
    {
        // Three quarters of a beat may repeat best, and yet have few hits of its own to tell the exact tempo by.
        Tempo tempo;
        for (const double multiple : {1.0, 4.0 / 3.0, 0.75, 1.5, 2.0 / 3.0})
        {
            const double lag = about * multiple;
            if (tempo.steady || lag < shortest || lag > longest)
                continue;
            if (const double length = multiple == 1.0 ? about : coarse(0.98 * lag, 1.02 * lag); length > 0)
                sum(length), tempo = fine();
        }
        if (tempo.steady)
        {
            const auto bar = barOf(tempo.beat);
            latest_ = bar.beat;
            const double frames = static_cast<double>(framesPerColumn_);
            // The song's first one, or the one that a song cut right at it begins just after.
            double first = bar.first + partsBegin(bar);
            first -= first >= dsp::BeatGrid::kBar - 0.1 ? dsp::BeatGrid::kBar : 0;
            grid.beat = bar.beat * frames;
            grid.downbeat = first * bar.beat * frames;
        }
    }
    grid_.publish(grid);
}

double SongBeats::coarse(double shortest, double longest) const noexcept
{
    if (! (energy_ > 0.0f) || ! std::isfinite(energy_))
        return 0;
    // Smoothed: a beat rarely lasts a whole number of columns.
    const auto repeat = [&](double lag) {
        const int i = static_cast<int>(lag);
        const auto f = static_cast<float>(lag - i);
        const auto at = [&](int k) {
            return 0.25f * (repeats_[index(k - 1)] + repeats_[index(k + 1)]) + 0.5f * repeats_[index(k)];
        };
        return at(i) + f * (at(i + 1) - at(i));
    };
    const auto heard = [&](double lag) {
        return 0.25f * (repeat(lag) + repeat(2 * lag) + repeat(3 * lag) + repeat(4 * lag)) / energy_;
    };
    // What repeats best, whatever multiple of the beat it is: barOf() tells.
    constexpr double kStep = 0.25;
    double best = 0, beat = 0;
    float found = 0;
    for (double lag = shortest; lag <= longest && 4 * lag < kLags - 3; lag += kStep)
    {
        const float sum = heard(lag);
        const double off = std::log2(60.0 * perSecond_ / lag / kUsualBpm) / kOctaves;
        const double score = static_cast<double>(sum) * (std::abs(lag - summed_) < 0.02 * lag ? kStay : 1.0) /
                             (1.0 + kPull * off * off);
        if (score > best)
            best = score, beat = lag, found = sum;
    }
    return found >= kLeastRepeat + kChance / std::sqrt(static_cast<float>(columns_.size())) ? beat : 0;
}

void SongBeats::sum(double beat) noexcept
{
    // The spectrum at the beat, its half and its quarter, brought down to 0 and added up in blocks: around there it then
    // takes a few additions a block. A tempo told anew that is nearly the last one goes on with the last one's sums.
    if (summed_ <= 0 || std::abs(beat / summed_ - 1.0) > kSame)
    {
        summed_ = beat;
        added_ = 0;
        for (std::size_t h = 0; h < kParts; ++h)
            re_[h].fill(0.0f), im_[h].fill(0.0f);
    }
    const double turn = 2.0 * std::numbers::pi / summed_;
    std::array<float, 4> stepRe {}, stepIm {};
    for (std::size_t h = 0; h < kParts; ++h)
        stepRe[h] = static_cast<float>(std::cos(turn * kTurns[h])), stepIm[h] = static_cast<float>(-std::sin(turn * kTurns[h]));
    const auto sr = F32x4::load(stepRe.data()), si = F32x4::load(stepIm.data());
    const std::size_t n = std::min(columns_.size(), kBlock * kMostBlocks);
    while (added_ < n)
    {
        const auto block = added_ / kBlock, end = std::min(n, (block + 1) * kBlock);
        std::array<float, 4> re {}, im {}, atRe {}, atIm {};
        for (std::size_t h = 0; h < kParts; ++h)
        {
            const double turned = std::remainder(turn * kTurns[h] * static_cast<double>(added_), 2.0 * std::numbers::pi);
            atRe[h] = static_cast<float>(std::cos(turned)), atIm[h] = static_cast<float>(-std::sin(turned));
            re[h] = re_[h][block], im[h] = im_[h][block];
        }
        auto r = F32x4::load(re.data()), i = F32x4::load(im.data());
        auto ar = F32x4::load(atRe.data()), ai = F32x4::load(atIm.data());
        for (; added_ < end; ++added_)
        {
            const auto& c = columns_[added_].rise.v;
            float rise = 0;
            for (std::size_t k = 0; k < kWeight.size(); ++k)
                rise += kWeight[k] * static_cast<float>(int {c[k]} * c[k]);
            const auto x = F32x4::splat(rise * kCode);
            r = r + x * ar;
            i = i + x * ai;
            const auto next = ar * sr - ai * si;
            ai = ar * si + ai * sr;
            ar = next;
        }
        r.store(re.data()), i.store(im.data());
        for (std::size_t h = 0; h < kParts; ++h)
            re_[h][block] = re[h], im_[h][block] = im[h];
        store::Pace::step();
    }
}

SongBeats::Tempo SongBeats::fine() noexcept
{
    using Complex = std::complex<double>;
    const auto blocks = (added_ + kBlock - 1) / kBlock;
    const double turn = 2.0 * std::numbers::pi / summed_;
    // How strong the three are together a little off the tempo, `turns` a block: four at a time, an eighth of a turn over
    // the song apart.
    const double range = kRange * turn * kBlock;
    const double apart = std::numbers::pi / (8.0 * static_cast<double>(blocks));
    const int steps = std::min(kMostSteps, static_cast<int>(range / apart) + 1);
    power_.fill(0.0f);
    for (std::size_t h = 0; h < kParts; ++h)
    {
        const auto wheel = [&](double by, F32x4& re, F32x4& im) { // of four neighbours
            std::array<float, 4> c, s;
            for (std::size_t k = 0; k < 4; ++k)
            {
                const double turns = (by + static_cast<double>(k)) * apart * kTurns[h];
                c[k] = static_cast<float>(std::cos(turns)), s[k] = static_cast<float>(-std::sin(turns));
            }
            re = F32x4::load(c.data()), im = F32x4::load(s.data());
        };
        F32x4 stepRe, stepIm;
        wheel(-steps, stepRe, stepIm);
        const auto onRe = F32x4::splat(static_cast<float>(std::cos(4 * apart * kTurns[h])));
        const auto onIm = F32x4::splat(static_cast<float>(-std::sin(4 * apart * kTurns[h])));
        for (int s = 0; s <= 2 * steps; s += 4)
        {
            auto atRe = F32x4::splat(1.0f), atIm = F32x4::zero(), re = F32x4::zero(), im = F32x4::zero();
            for (std::size_t b = 0; b < blocks; ++b)
            {
                const auto br = F32x4::splat(re_[h][b]), bi = F32x4::splat(im_[h][b]);
                re = re + atRe * br - atIm * bi;
                im = im + atRe * bi + atIm * br;
                const auto next = atRe * stepRe - atIm * stepIm;
                atIm = atRe * stepIm + atIm * stepRe;
                atRe = next;
            }
            float* const power = power_.data() + s;
            (F32x4::load(power) + re * re + im * im).store(power);
            const auto next = stepRe * onRe - stepIm * onIm;
            stepIm = stepRe * onIm + stepIm * onRe;
            stepRe = next;
            store::Pace::step();
        }
    }
    const auto top = std::max_element(power_.begin(), power_.begin() + 2 * steps + 1);
    const auto best = static_cast<int>(top - power_.begin());
    const double most = static_cast<double>(*top);
    const double left = best > 0 ? static_cast<double>(*(top - 1)) : most;
    const double right = best < 2 * steps ? static_cast<double>(*(top + 1)) : most;
    const double bend = left - 2 * most + right;
    const double turns = (best - steps + (bend < 0 ? std::clamp(0.5 * (left - right) / bend, -0.5, 0.5) : 0.0)) * apart;

    // Parts of at most eight seconds, each with its own beat's place: on one line they add up. Told from the strong ones
    // of the three: there may be little on the beat alone, and a loose player is least steady in quarters of it.
    const auto length = std::clamp<std::size_t>(blocks / 4, 1, 8);
    std::array<double, kParts> strong {}, lined {};
    for (std::size_t h = 0; h < kParts; ++h)
    {
        const Complex step = std::polar(1.0, -turns * kTurns[h]);
        Complex at = 1.0, all = 0.0;
        double each = 0;
        for (std::size_t b = 0; b < blocks; b += length)
        {
            double re = 0, im = 0;
            for (auto i = b; i < std::min(blocks, b + length); ++i)
            {
                const double br = static_cast<double>(re_[h][i]), bi = static_cast<double>(im_[h][i]);
                re += at.real() * br - at.imag() * bi;
                im += at.real() * bi + at.imag() * br;
                at = {at.real() * step.real() - at.imag() * step.imag(), at.real() * step.imag() + at.imag() * step.real()};
            }
            all += Complex(re, im);
            each += std::sqrt(re * re + im * im);
        }
        strong[h] = each, lined[h] = std::abs(all);
    }
    double steady = 0;
    const double strongest = *std::max_element(strong.begin(), strong.end());
    for (std::size_t h = 0; h < kParts; ++h)
        if (strong[h] > 0 && strong[h] >= kStrong * strongest && best > 0 && best < 2 * steps) // the peak of all, not a slope
            steady = std::max(steady, lined[h] / strong[h]);
    const auto parts = static_cast<double>((blocks + length - 1) / length);
    return {2.0 * std::numbers::pi / (turn + turns / kBlock),
            steady >= std::min(kSteady, kLeastSteady + kBySteady / std::sqrt(parts))};
}

void SongBeats::lay() noexcept
{
    // Where in its bar a column lies, as a fraction of 32 bits: it starts over by itself. All bars go in one pass over
    // the song: that is more than half a megabyte to read.
    std::size_t earliest = columns_.size();
    for (int k = 0; k < tried_; ++k)
    {
        auto& b = bars_[index(k)];
        const auto step = static_cast<std::uint32_t>(std::llround(4294967296.0 / (dsp::BeatGrid::kBar * b.beat)));
        // Integer binning is repeatable. Reuse only the prefix accumulated with the identical step.
        if (b.step == step)
        {
            earliest = std::min(earliest, b.laid);
            continue;
        }
        earliest = b.laid = 0;
        for (auto& s : b.sums)
            s.fill(0);
        b.counts.fill(0);
        b.step = step;
        b.at = 0;
    }
    for (std::size_t from = earliest; from < columns_.size(); from += 256)
    {
        const auto to = std::min(columns_.size(), from + 256);
        for (int k = 0; k < tried_; ++k)
        {
            auto& b = bars_[index(k)];
            if (to <= b.laid)
                continue;
            auto at = b.at;
            for (auto i = b.laid; i < to; ++i, at += b.step)
            {
                const auto bin = static_cast<std::size_t>((at >> 16) * static_cast<std::uint32_t>(kBarBins) >> 16);
                auto squares = Squares::load(b.sums[bin].data());
                squares.add(columns_[i].rise.v.data());
                squares.store(b.sums[bin].data());
                ++b.counts[bin];
            }
            b.at = at;
            b.laid = to;
            store::Pace::point();
        }
    }
}

// How far each place in such a bar looks like the bar's first beat; the most into `best`, its bin into `at`.
void SongBeats::judge(const Bar& bar, float& best, int& at) noexcept
{
    const auto around = [](std::size_t i) {
        return std::pair {i > 0 ? i - 1 : index(kBarBins - 1), i + 1 < index(kBarBins) ? i + 1 : 0};
    };
    std::array<float, 4> mean {};
    for (std::size_t i = 0; i < hits_.size(); ++i)
    {
        const auto [before, after] = around(i);
        const float per = kCode / static_cast<float>(std::max(1u, bar.counts[before] + 2 * bar.counts[i] + bar.counts[after]));
        for (std::size_t b = 0; b < 3; ++b)
        {
            hits_[i][b] = static_cast<float>(bar.sums[before][b] + 2 * bar.sums[i][b] + bar.sums[after][b]) * per;
            mean[b] += hits_[i][b] / static_cast<float>(kBarBins);
        }
    }
    for (std::size_t b = 0; b < 3; ++b)
        mean[b] = mean[b] > 0 ? 1.0f / mean[b] : 0.0f;
    for (auto& h : hits_)
    {
        for (std::size_t b = 0; b < 3; ++b)
            h[b] = std::sqrt(h[b] * mean[b]);
        h[3] = std::sqrt(h[0] * std::max(h[1], h[2]));
    }
    std::array<F32x4, kBarOf.size()> of;
    for (std::size_t s = 0; s < of.size(); ++s)
    {
        std::array<float, 4> w;
        std::copy(kBarOf[s].begin(), kBarOf[s].end(), w.begin());
        of[s] = F32x4::load(w.data());
    }
    constexpr auto kStep = static_cast<std::size_t>(kBarBins) / kBarOf.size();
    best = -1e9f;
    for (std::size_t i = 0; i < hits_.size(); ++i)
    {
        auto sum = F32x4::zero();
        auto bin = i;
        for (const auto& w : of)
        {
            sum = sum + w * F32x4::load(hits_[bin].data());
            bin += kStep;
            bin -= bin >= hits_.size() ? hits_.size() : 0;
        }
        looks_[i] = horizontalSum(sum);
        if (looks_[i] > best)
            best = looks_[i], at = static_cast<int>(i);
    }
    store::Pace::step();
}

SongBeats::Found SongBeats::barOf(double beat) noexcept
{
    const double minutes = static_cast<double>(columns_.size()) / perSecond_ / 60.0;
    tried_ = 0;
    for (const double multiple : kMultiples)
    {
        double bpm = 60.0 * perSecond_ / (beat * multiple);
        if (tried_ == kMostTried || bpm < kMinBpm - 0.5 || bpm > kMaxBpm + 0.5)
            continue;
        // The round number is meant when it is this near.
        const double round = std::round(bpm);
        bars_[index(tried_++)].beat = 60.0 * perSecond_ / (std::abs(bpm - round) * minutes < kMeant ? round : bpm);
    }
    lay();
    int which = 0, bin = 0;
    float most = -1e9f;
    for (int k = 0; k < tried_; ++k)
    {
        float best = 0;
        int at = 0;
        judge(bars_[index(k)], best, at);
        if (std::abs(bars_[index(k)].beat / latest_ - 1.0) < 0.01) // latest_ = 0: never
            best += kSaidSo;
        if (best > most)
            most = best, which = k, bin = at;
    }
    const auto& bar = bars_[index(which)];
    if (which + 1 < tried_)
        judge(bar, most, bin); // looks_ is the last one's
    Found out;
    out.beat = bar.beat;
    // Which beat of the song it is, and how well the others would do.
    constexpr int kPerBeat = kBarBins / dsp::BeatGrid::kBar;
    out.first = bin / kPerBeat;
    for (int k = 0; k < dsp::BeatGrid::kBar; ++k)
        out.looks[index(k)] = looks_[index((bin + k * kPerBeat) % kBarBins)];
    out.first += place(bar, bin % kPerBeat);
    return out;
}

// The beat's exact place near a bin of it, in beats: the middle of the hits there, all of the bar's beats together.
double SongBeats::place(const Bar& bar, int near) const noexcept
{
    constexpr int kPerBeat = kBarBins / dsp::BeatGrid::kBar, kFar = 5;
    std::array<std::array<float, 3>, static_cast<std::size_t>(2 * kFar + 1)> bins {};
    std::array<float, 3> most {};
    for (int i = -kFar; i <= kFar; ++i)
    {
        std::array<std::uint32_t, 3> sums {};
        std::uint32_t count = 0;
        for (int beat = 0; beat < dsp::BeatGrid::kBar; ++beat)
        {
            const auto bin = index((near + i + (beat + 1) * kPerBeat) % kBarBins);
            for (std::size_t b = 0; b < 3; ++b)
                sums[b] += bar.sums[bin][b];
            count += bar.counts[bin];
        }
        for (std::size_t b = 0; b < 3; ++b)
        {
            auto& v = bins[index(i + kFar)][b];
            v = static_cast<float>(sums[b]) / static_cast<float>(std::max(1u, count));
            most[b] = std::max(most[b], v);
        }
    }
    const auto score = [&](int i) {
        const auto part = [&](std::size_t b) { return most[b] > 0 ? bins[index(i + kFar)][b] / most[b] : 0.0f; };
        const float low = part(0), click = 0.5f * (part(1) + part(2));
        return low + 0.5f * click + low * click;
    };
    int best = 0;
    float top = -1;
    for (int i = -2; i <= 2; ++i)
        if (const float wide = score(i - 1) + 2 * score(i) + score(i + 1); wide > top)
            top = wide, best = i;
    float weight = 0, sum = 0;
    for (int i = best - 3; i <= best + 3; ++i)
    {
        const float s = score(i) * score(i);
        weight += s;
        sum += s * static_cast<float>(i);
    }
    return (near + 0.5 + static_cast<double>(weight > 0 ? sum / weight : 0.0f)) / kPerBeat;
}

int SongBeats::partsBegin(const Found& bar) noexcept
{
    const double beat = bar.beat, first = std::fmod(bar.first, 1.0) * beat; // (a little before the song, it may be)
    const int skipped = static_cast<int>(bar.first); // beats of the song
    beats_.clear();
    const auto n = static_cast<std::int64_t>(columns_.size());
    for (double at = first; static_cast<std::int64_t>(at + beat) < n && beats_.size() < beats_.capacity(); at += beat)
    {
        const auto from = std::max<std::int64_t>(0, static_cast<std::int64_t>(at)), to = static_cast<std::int64_t>(at + beat);
        Squares rise, level;
        for (auto i = std::max<std::int64_t>(0, from - 1); i <= std::min(n - 1, from + 2); ++i)
            rise.add(columns_[static_cast<std::size_t>(i)].rise.v.data());
        for (auto i = from; i < to; ++i)
            level.add(columns_[static_cast<std::size_t>(i)].level.v.data());
        const Beat b {rise.values(kCode), level.values(kCode / static_cast<float>(to - from))};
        store::Pace::step();
        beats_.push_back(b); // rt-ok: reserved; not the audio thread
    }
    constexpr int kBar = dsp::BeatGrid::kBar;
    const int count = static_cast<int>(beats_.size());

    // Where the song changes: the two bars after a beat against the two before it. Each of the largest differences
    // around votes for its beat.
    constexpr int kSpan = 2 * kBar;
    std::array<float, static_cast<std::size_t>(kBar)> changes {};
    const auto change = [&](int b) {
        if (b < kBar || b + kBar > count)
            return 0.0f;
        const int span = std::min({kSpan, b, count - b});
        auto before = F32x4::zero(), after = F32x4::zero();
        for (int i = 0; i < span; ++i)
        {
            before = before + F32x4::load(beats_[index(b - 1 - i)].level.data());
            after = after + F32x4::load(beats_[index(b + i)].level.data());
        }
        std::array<float, 4> apart, both;
        abs(after - before).store(apart.data());
        (after + before).store(both.data());
        float sum = 0;
        for (std::size_t k = 0; k < 3; ++k)
            sum += apart[k] / (both[k] + 1e-3f * static_cast<float>(span));
        return sum;
    };
    std::array<float, static_cast<std::size_t>(2 * kBar)> recent {}; // change() of beats b − 4 … b + 3
    for (int b = 0; b < count; ++b)
    {
        std::rotate(recent.begin(), recent.begin() + 1, recent.end());
        recent.back() = change(b);
        const int middle = b - (kBar - 1);
        const float here = recent[index(kBar)];
        if (middle >= 0 && here > 0.15f && here >= *std::max_element(recent.begin(), recent.end()))
            changes[index(middle % kBar)] += here * here;
    }
    float all = 0, loud = 0;
    for (const float c : changes)
        all += c;
    for (const auto& b : beats_)
        loud = std::max(loud, b.rise[0]);
    const auto start = std::find_if(beats_.begin(), beats_.end(), [&](const Beat& b) { return b.rise[0] > 0.5f * loud; });
    int best = 0;
    float most = -1e9f;
    for (int k = 0; k < kBar; ++k)
    {
        const int b = (skipped + k) % kBar;
        const float score = bar.looks[index(k)] + kPartBegins * changes[index(b)] / (all + 1.0f) +
                            (start != beats_.end() && (start - beats_.begin()) % kBar == b ? kBeatBegins : 0.0f);
        if (score > most)
            most = score, best = b - skipped;
    }
    return best;
}
} // namespace services::decks
