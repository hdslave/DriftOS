// TWO BAND: streaming adaptation of tristantinus's SP-16 APP LockedTwoBand design.
// The head supplies a continuous stereo stream, including region boundaries, reverse and loop seams. Keep a
// bounded history instead of preparing a second copy of every sample. Both bands follow one source clock and
// the same hit markers, but align their overlapping grains independently. No allocation or locks while playing.
#include "dsp/stretch/TimeStretcher.h"

#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace dsp::stretch
{
namespace
{
// Rebase by a whole ring on long loops. The A9 converts 32-bit frame numbers directly in VFP.
using Frame = std::int32_t;
constexpr int kTile = 256;
constexpr int kGuard = 2 * kTile;
constexpr int kAhead = 8192;
constexpr int kBassHop = 2048, kTrebleHop = 1024;
constexpr int kBassSearch = 1400, kTrebleSearch = 384;
// At most two hops at 4x consumption and 0.5x pitch, plus the search radius, behind the clock.
// Reserve the rest for lookahead so slow playback pitched up an octave can finish the bass overlap.
constexpr int kRing = 32768;
static_assert(kRing > 7 * kBassHop + kBassSearch + kAhead);
static_assert(kRing / 2 > 7 * kTrebleHop + kTrebleSearch + kAhead);
constexpr Frame kNoHit = std::numeric_limits<Frame>::max();

struct Stereo
{
    float l, r;
    Stereo operator+(Stereo b) const noexcept { return {l + b.l, r + b.r}; }
    Stereo operator-(Stereo b) const noexcept { return {l - b.l, r - b.r}; }
    Stereo operator*(float g) const noexcept { return {l * g, r * g}; }
};

template <int Size> struct BandData
{
    Stereo samples[Size];
    Stereo& at(Frame i) noexcept { return samples[i & (Size - 1)]; }
    Stereo read(double pos, Frame end) const noexcept
    {
        if (pos >= static_cast<double>(end))
            return {};
        const Frame i = static_cast<Frame>(pos);
        const auto a = samples[i & (Size - 1)];
        const Stereo b = i + 1 < end ? samples[(i + 1) & (Size - 1)] : Stereo{};
        return a + (b - a) * static_cast<float>(pos - static_cast<double>(i));
    }
};

// Two cascaded 150 Hz poles forward, then backward. For the reverse pass include two tiles of the future so
// truncating the filter tail has negligible effect at a tile boundary. The residual reconstructs the original.
class Splitter
{
public:
    void prepare(double rate) noexcept
    {
        pole_ = static_cast<float>(std::exp(-2.0 * kernels::kPiD * 150.0 / rate));
        minGap_ = static_cast<Frame>(0.040 * rate);
    }

    void reset() noexcept
    {
        written = ready = head_ = tail_ = 0;
        first_ = second_ = {};
        peak_ = energy_ = 0.0f;
        history_ = {};
        last_ = -minGap_;
    }

    void push(Stereo x) noexcept
    {
        high.at(written) = x;
        forward_[written & (4 * kTile - 1)] = filter(x, first_, second_);
        energy_ += x.l * x.l + x.r * x.r;
        ++written;
        if ((written & (kTile - 1)) != 0)
            return;
        detect();
        if (written <= kGuard)
            return;
        Stereo a{}, b{};
        for (Frame i = written; i-- > ready;)
        {
            const auto bass = filter(forward_[i & (4 * kTile - 1)], a, b);
            if (i < ready + kTile)
            {
                low.at(i) = bass;
                high.at(i) = high.at(i) - bass;
            }
        }
        ready += kTile;
    }

    Frame next() const noexcept { return head_ != tail_ ? hits_[head_ & (kMarkers - 1)] : kNoHit; }
    void pop() noexcept { ++head_; }

    void rebase() noexcept
    {
        written -= kRing;
        ready -= kRing;
        last_ = std::max(-minGap_, last_ - kRing);
        for (unsigned i = head_; i != tail_; ++i)
            hits_[i & (kMarkers - 1)] -= kRing;
    }

    BandData<kRing> low;
    BandData<kRing / 2> high;
    Frame written = 0, ready = 0;

private:
    Stereo filter(Stereo x, Stereo& a, Stereo& b) const noexcept
    {
        a = x + (a - x) * pole_;
        b = a + (b - a) * pole_;
        return b;
    }

    void detect() noexcept
    {
        // Compare each tile with its three predecessors. A running peak replaces the whole-file peak.
        const Frame start = written - kTile;
        const float before = (history_[0] + history_[1] + history_[2]) / 3.0f;
        peak_ = std::max(energy_, peak_ * 0.995f);
        // A zero-padded one-shot needs an end marker too. Otherwise a slow grain can ring past the
        // mapped end or a fast one can run out before the last overlap. The previous tile is still raw.
        if (energy_ == 0.0f && history_[2] > 0.0f && start >= 2 * kTile && start - last_ > kTile &&
            tail_ - head_ < kMarkers)
        {
            Frame stop = start;
            while (stop > start - kTile && high.at(stop - 1).l == 0.0f && high.at(stop - 1).r == 0.0f)
                --stop;
            hits_[tail_++ & (kMarkers - 1)] = stop;
        }
        // The first three tiles have no complete energy history. Anchor the first non-silent sample
        // after leading zeros so pitching up cannot step straight over a short attack.
        if (start < 3 * kTile && before == 0.0f && energy_ > 0.0f)
        {
            Frame hit = start;
            while (hit < written && high.at(hit).l == 0.0f && high.at(hit).r == 0.0f)
                ++hit;
            if (hit > 0 && hit < written)
                hits_[tail_++ & (kMarkers - 1)] = hit;
        }
        if (start >= 3 * kTile && energy_ > peak_ * 0.01f && energy_ > 4.0f * before + 1.0e-9f)
        {
            auto magnitude = [&](Frame i)
            {
                const auto x = high.at(i);
                return std::abs(x.l) + std::abs(x.r);
            };
            float top = 0.0f;
            for (Frame i = start; i < written; ++i)
                top = std::max(top, magnitude(i));
            Frame hit = start;
            while (hit < written && magnitude(hit) < top * 0.3f)
                ++hit;
            if (hit - last_ > minGap_ && tail_ - head_ < kMarkers)
            {
                hits_[tail_++ & (kMarkers - 1)] = hit;
                last_ = hit;
            }
        }
        history_ = {history_[1], history_[2], energy_};
        energy_ = 0.0f;
    }

    static constexpr int kMarkers = 64;
    Frame hits_[kMarkers], minGap_ = 0, last_ = 0;
    unsigned head_ = 0, tail_ = 0;
    float pole_ = 0.0f, energy_ = 0.0f, peak_ = 0.0f;
    std::array<float, 3> history_{};
    Stereo first_{}, second_{}, forward_[4 * kTile];
};

// Normalised stereo correlation. Cache the continuation and a decimated strip around the next nominal
// position. Adjacent candidates share all but one point. Spread the dot products over the second half-hop.
template <int Hop, int Radius> class Band
{
    using Data = BandData<Hop == kBassHop ? kRing : kRing / 2>;
    static constexpr int kStep = Hop / 256;
    static constexpr int kCount = 2 * Radius / kStep + 1;
    static constexpr int kPoints = 128;

public:
    void prepare() noexcept
    {
        for (int i = 0; i < Hop; ++i)
            window_[i] = 0.5f - 0.5f * std::cos(kernels::kPi * static_cast<float>(i) / Hop);
    }

    void restart(Frame at, bool cheap) noexcept
    {
        start_ = at;
        current_ = static_cast<double>(at);
        phase_ = 0;
        searching_ = false;
        first_ = true;
        points_ = cheap ? kPoints / 2 : kPoints;
    }

    void rebase() noexcept
    {
        start_ = std::max(0, start_ - kRing);
        current_ -= kRing;
        if (! first_)
            previous_ -= kRing;
        if (searching_ && phase_ >= Hop / 2)
            origin_ -= kRing;
    }

    Stereo sample(const Data& data, double clock, double speed, double pitch, Frame end) noexcept
    {
        if (phase_ == Hop)
        {
            previous_ = current_;
            // A sudden tempo change can put the previous prediction outside this hop's search range.
            const double chosen = searching_ ? refined() : clock;
            current_ = std::abs(chosen - clock) <= Radius + 1 && chosen >= static_cast<double>(start_) &&
                               chosen < static_cast<double>(end)
                           ? chosen
                           : clock;
            first_ = false;
            phase_ = 0;
        }
        if (phase_ == Hop / 2)
            startSearch(data, clock + speed * (Hop / 2), current_ + pitch * (Hop / 2), pitch - speed, end);
        if (phase_ >= Hop / 2 && searching_ && (phase_ & 31) == 0)
            advanceSearch((phase_ + 32 - Hop / 2) * kCount / (Hop / 2));

        Stereo y = data.read(current_, end);
        if (! first_)
        {
            const auto tail = data.read(previous_, end);
            y = tail + (y - tail) * window_[phase_];
            previous_ += pitch;
        }
        current_ += pitch;
        ++phase_;
        return y;
    }

private:
    void startSearch(const Data& data, double target, double natural, double drift, Frame end) noexcept
    {
        searching_ = false;
        if (std::abs(target - natural) < 1.0e-6 || target >= static_cast<double>(end) ||
            natural >= static_cast<double>(end))
            return;
        // Use the side signal if the channels cancel in the mid. The channels always share one
        // alignment. Borrow the candidate buffer for the side samples until the choice is made.
        float midEnergy = 0.0f, sideEnergy = 0.0f;
        for (int k = 0; k < points_; ++k)
        {
            const auto x = data.read(natural + k * kStep, end);
            reference_[k] = x.l + x.r;
            strip_[k] = x.l - x.r;
            midEnergy += reference_[k] * reference_[k];
            sideEnergy += strip_[k] * strip_[k];
        }
        if (midEnergy == 0.0f && sideEnergy == 0.0f)
            return;
        const bool side = midEnergy < 0.01f * sideEnergy;
        if (side)
            std::copy_n(strip_, points_, reference_);
        // At high pitch and slow playback a grain can outrun the input. Leave enough source for both
        // halves of its window, even with the filter guard and a partially filled tile.
        const double room = kAhead - kGuard - kTile - 2 * Hop * drift;
        lastCandidate_ = static_cast<int>((Radius + room) / kStep);
        origin_ = target - Radius;
        for (int k = 0; k < kCount + points_ - 1; ++k)
        {
            const double p = origin_ + k * kStep;
            const auto x = p < static_cast<double>(start_) ? Stereo{} : data.read(p, end);
            strip_[k] = side ? x.l - x.r : x.l + x.r;
        }
        // Each alignment advances by one decimated sample. Sum the first window once, then
        // replace just its outgoing sample. Double precision keeps quiet passages after a hit stable.
        energy_ = 0.0;
        for (int k = 0; k < points_; ++k)
            energy_ += static_cast<double>(strip_[k] * strip_[k]);
        best_ = kCount / 2;
        bestScore_ = 0.0f;
        candidate_ = 0;
        searching_ = true;
    }

    void advanceSearch(int until) noexcept
    {
        constexpr int kBatch = (kCount * 32 + Hop / 2 - 1) / (Hop / 2);
        float dots[kBatch];
        const int n = until - candidate_;
        kernels::dotRun(strip_ + candidate_, 1, reference_, points_, dots, n);
        for (int i = 0; i < n; ++i, ++candidate_)
        {
            const float* x = strip_ + candidate_;
            if (candidate_ > 0)
                energy_ += static_cast<double>(x[points_ - 1] * x[points_ - 1]) - static_cast<double>(x[-1] * x[-1]);
            const double pos = origin_ + candidate_ * kStep;
            scores_[candidate_] = 0;
            if (candidate_ > lastCandidate_ || pos < static_cast<double>(start_) || dots[i] <= 0.0f || energy_ <= 0.0)
                continue;
            const float score = dots[i] * dots[i] / (static_cast<float>(energy_) + 1.0e-9f);
            scores_[candidate_] = score;
            if (score > bestScore_)
            {
                bestScore_ = score;
                best_ = candidate_;
            }
        }
    }

    // Interpolate the peak rather than accumulating a different rounding error on each side of the crossover.
    double refined() const noexcept
    {
        double offset = best_;
        if (best_ > 0 && best_ < kCount - 1)
        {
            const float l = scores_[best_ - 1], r = scores_[best_ + 1];
            const float curvature = (bestScore_ - l) + (bestScore_ - r);
            if (curvature > 0.0f)
                offset += 0.5 * static_cast<double>((r - l) / curvature);
        }
        return origin_ + offset * kStep;
    }

    double current_ = 0, previous_ = 0, origin_ = 0, energy_ = 0;
    int best_ = 0, lastCandidate_ = 0;
    float scores_[kCount];
    Frame start_ = 0;
    float bestScore_ = 0;
    int phase_ = 0, points_ = kPoints, candidate_ = 0;
    bool first_ = true, searching_ = false;
    float window_[Hop], reference_[kPoints], strip_[kCount + kPoints];
};

class TwoBandStretcher final : public TimeStretcher
{
public:
    void prepare(double rate, int, int channels) override
    {
        const double fs = rate > 0 && std::isfinite(rate) ? rate : 44100.0;
        stereo_ = channels >= 2;
        split_.prepare(fs);
        bass_.prepare();
        treble_.prepare();
        fade_ = std::max(1.0, 0.005 * fs);
        reset();
    }

    void reset() noexcept override
    {
        split_.reset();
        clock_ = 0;
        lead_ = 4 * kTile;
        cheap_ = pendingCheap_;
        restart(0);
    }
    bool hasQualityTiers() const noexcept override { return true; }
    void setQuality(int tier) noexcept override { pendingCheap_ = tier > 0; }
    int latencySamples() const noexcept override { return 0; }
    void setRatios(double time, double pitch) noexcept override
    {
        speed_ = std::isfinite(time) ? 1.0 / std::clamp(time, 0.25, 4.0) : 1.0;
        pitch_ = std::isfinite(pitch) ? std::clamp(pitch, 0.5, 2.0) : 1.0;
    }

    // Grow the lookahead gradually so a pad hit doesn't have to process the full search history at once.
    int framesNeeded(int n) const noexcept override
    {
        if (n <= 0)
            return 0;
        const Frame last = static_cast<Frame>(clock_ + n * speed_) + std::min(kAhead, lead_ + 4 * n);
        return static_cast<int>(std::max<Frame>(0, last - split_.written));
    }

    int process(const float* const* in, int frames, float* const* out, int n) noexcept override
    {
        int fed = 0;
        for (int i = 0; i < n; ++i)
        {
            lead_ = std::min(kAhead, lead_ + 4);
            const Frame need = static_cast<Frame>(clock_) + lead_;
            while (fed < frames && split_.written < need)
            {
                split_.push({in[0][fed], in[stereo_ ? 1 : 0][fed]});
                ++fed;
            }
            const auto hit = split_.next();
            if (clock_ >= static_cast<double>(hit))
            {
                restart(hit);
                split_.pop();
            }
            const Frame end = std::min(split_.next(), split_.ready);
            Stereo y = bass_.sample(split_.low, clock_, speed_, pitch_, end) +
                       treble_.sample(split_.high, clock_, speed_, pitch_, end);
            // Finish the short crossfade *at* the hit so even a single-sample attack passes at full level.
            // Neither band of the old piece may borrow the next attack, even when transposed up.
            const double left = static_cast<double>(split_.next()) - clock_;
            if (left < fade_ * speed_ && end == split_.next() && static_cast<double>(end - piece_) > fade_ * 4.0)
            {
                const double pos = static_cast<double>(end) - left * pitch_ / speed_;
                const auto next = split_.low.read(pos, end) + split_.high.read(pos, end);
                y = y + (next - y) * static_cast<float>(1.0 - left / (fade_ * speed_));
            }
            out[0][i] = y.l;
            if (stereo_)
                out[1][i] = y.r;
            clock_ += speed_;
            // Rebase on the same sample for every host block size.
            if (clock_ >= 2 * kRing)
            {
                clock_ -= kRing;
                piece_ = std::max(0, piece_ - kRing);
                split_.rebase();
                bass_.rebase();
                treble_.rebase();
            }
        }
        for (; fed < frames; ++fed)
            split_.push({in[0][fed], in[stereo_ ? 1 : 0][fed]});
        return n;
    }

private:
    void restart(Frame at) noexcept
    {
        piece_ = at;
        bass_.restart(at, cheap_);
        treble_.restart(at, cheap_);
    }

    Splitter split_;
    Band<kBassHop, kBassSearch> bass_;
    Band<kTrebleHop, kTrebleSearch> treble_;
    double speed_ = 1.0, pitch_ = 1.0, clock_ = 0, fade_ = 220;
    Frame piece_ = 0;
    int lead_ = 0;
    bool stereo_ = true, cheap_ = false, pendingCheap_ = false;
};
} // namespace

std::unique_ptr<TimeStretcher> makeTwoBand()
{
    return std::make_unique<TwoBandStretcher>(); // rt-ok: factory, message thread
}
} // namespace dsp::stretch
