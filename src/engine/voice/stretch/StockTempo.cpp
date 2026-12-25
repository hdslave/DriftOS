#include "engine/voice/stretch/StockTempo.h"

#include "base/IntMath.h"
#include "engine/Block.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::voice::stretch
{
namespace
{
using kernels::kOne;
// Allow a 36 ms drift at 44.1 kHz before realigning. A ±512-frame search
// covers a full period down to 44 Hz. Space the same twelve probes over
// about 6 ms so a low note's slope participates in the match.
constexpr int kCorrection = 1600;
constexpr int kSearch = 512;
constexpr int kStride = 23;
constexpr int kProbe = 12 * kStride;

// The best place around `center` for what plays at `first`. at(c, i) and near(c, i): channel c's value i frames into the
// note's direction, `near` only for the places searched.
template <typename At, typename Near>
Fixed bestMatch(Fixed target, std::int64_t first, std::int64_t center, int firstLag, int lastLag, int channels,
                const At& at, const Near& near) noexcept
{
    float reference[2][kProbe / kStride] {};
    float referenceEnergy = 0.0f;
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < kProbe; i += kStride)
        {
            const float value = at(c, first + i);
            reference[c][i / kStride] = value;
            referenceEnergy += value * value;
        }
    if (referenceEnergy < 1.0e-12f)
        return target;

    float best = -2.0f;
    int shift = 0;
    const auto scoreLag = [&](int lag) {
        const auto start = center + lag;
        float dot = 0.0f, energy = 0.0f;
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < kProbe; i += kStride)
            {
                const float sample = near(c, start + i);
                dot += reference[c][i / kStride] * sample;
                energy += sample * sample;
            }
        // Signed squared correlation preserves the ranking without a square root at every lag.
        const float score = dot * std::abs(dot) / (referenceEnergy * energy + 1.0e-12f) -
                            1.0e-6f * static_cast<float>(std::abs(lag));
        if (score > best)
        {
            best = score;
            shift = lag;
        }
    };
    // Coarse, then fine. The wider search takes at most 48 correlations per splice.
    scoreLag(0);
    for (int lag = firstLag; lag <= lastLag; lag += 32)
        scoreLag(lag);
    for (int step : {4, 1})
    {
        const int radius = step == 4 ? 16 : 2;
        const int centerLag = shift;
        for (int lag = std::max(firstLag, centerLag - radius); lag <= std::min(lastLag, centerLag + radius); lag += step)
            if (lag != centerLag)
                scoreLag(lag);
    }
    return target + shift * kOne;
}

// Match at source rate ahead of the splice. Weight both sides alike and favor the requested position on ties.
Fixed match(const Head& h, Fixed from, Fixed target, Fixed lo, Fixed hi) noexcept
{
    const auto& b = *h.buf;
    const auto first = kernels::indexOf(from);
    const auto center = kernels::indexOf(target);
    const auto lower = kernels::indexOf(lo);
    const auto upper = kernels::indexOf(hi);
    if (first < lower || first + kProbe > upper || center < lower || center + kProbe > upper)
        return target;

    const int firstLag = static_cast<int>(std::max<std::int64_t>(-kSearch, lower - center));
    const int lastLag = static_cast<int>(std::min<std::int64_t>(kSearch, upper - kProbe - center));
    const int channels = b.channels == 2 ? 2 : 1;
    if (b.streamed()) // both stretches of it at once: a value at a time would ask 2,000 times whether it is there
    {
        constexpr int span = 2 * kSearch + kProbe + 1;
        alignas(16) float reference[2][kProbe], around[2][span];
        const auto begin = center + firstLag;
        const int length = lastLag - firstLag + kProbe;
        const auto read = [&](int c, std::int64_t start, int count, float* out) {
            // Against the note's direction the last place read is the first frame.
            dsp::readFrames(b, c, h.dir > 0 ? start : -(start + count - 1), count, out);
            if (h.dir < 0)
                std::reverse(out, out + count);
        };
        for (int c = 0; c < channels; ++c)
        {
            read(c, first, kProbe, reference[c]);
            read(c, begin, length, around[c]);
        }
        return bestMatch(target, first, center, firstLag, lastLag, channels,
                         [&](int c, std::int64_t i) { return reference[c][i - first]; },
                         [&](int c, std::int64_t i) { return around[c][i - begin]; });
    }
    return dsp::visitChannels(b, [&](const auto* left, const auto* right) {
        const decltype(left) samples[] = {left, right};
        const auto at = [&](int c, std::int64_t i) { return dsp::toFloat(samples[c][h.dir * i]); };
        return bestMatch(target, first, center, firstLag, lastLag, channels, at, at);
    });
}
} // namespace

void StockTempo::reset() noexcept
{
    started_ = false;
    error_ = 0;
    fade_ = fadeLength_ = 0;
    tone_.zero();
}

void StockTempo::setRatios(double timeRatio, double pitchScale) noexcept
{
    tempo_ = 1.0 / std::clamp(timeRatio, 0.5, 2.0);
    pitch_ = pitchScale;
}

bool StockTempo::render(Head& h, float* const out[2], int frames, float* const scratch[2]) noexcept
{
    if (! started_)
    {
        cursor_ = h.d;
        started_ = true;
    }
    const Fixed pitchStep = std::max<Fixed>(1, kernels::toFixed(kernels::fromFixed(h.step) * pitch_));
    Head clock = h;
    clock.step = std::max<Fixed>(1, kernels::toFixed(kernels::fromFixed(h.step) * tempo_));
    const int count = skipHead(clock, frames);

    const Fixed lo = h.startD;
    const Fixed hi = h.loop ? h.loopEndD : h.stopD;
    const Fixed span = hi - lo;
    const Fixed threshold = std::clamp(span / 4, 8 * kOne, kCorrection * kOne);
    const Fixed delta = clock.step - pitchStep;
    // A pitched reader can reach the end before the tempo clock does. Leave enough
    // material for a final splice even when the boundary falls inside a block.
    const Fixed margin = std::min(span / 3, 32 * pitchStep);
    Head reader = h;
    reader.step = pitchStep;
    reader.interp = InterpolatorKind::Linear;
    alignas(16) float second[2][kBlockFrames];
    for (int at = 0; at < count;)
    {
        const bool nearEnd = ! h.loop && hi - cursor_ <= margin;
        const Fixed goal = h.loop ? cursor_ + error_ : h.d + at * clock.step;
        if (fade_ == 0 && (std::abs(error_) >= threshold || (nearEnd && (delta != 0 || error_ != 0))))
        {
            // The incoming reader must cover the rest of the note or be able to
            // hand off again. A correlation peak too near the end would leave a gap.
            const Fixed latest = h.loop ? hi - kOne
                : hi - std::min(2 * margin, pitchStep * base::stepsUntil(goal, hi, clock.step, 64));
            const Fixed target = h.loop && (goal < lo || goal >= hi)
                ? hi - h.loopLen + base::modNear(base::modNear(goal - hi, h.loopLen) + h.loopLen, h.loopLen)
                : std::clamp(goal, lo, latest);
            if (h.loop || (nearEnd ? cursor_ > latest : target != cursor_))
            {
                incoming_ = std::min(latest, match(h, cursor_, target, lo, hi));
                error_ = (h.loop ? 0 : goal - target) + target - incoming_;
                // Finish before either side runs out. Keep one margin on the new side
                // for the next correction.
                const Fixed cover = h.loop ? span : std::min(hi - cursor_, hi - incoming_ - margin);
                const auto length = std::min(span / (8 * pitchStep), cover / pitchStep);
                fade_ = fadeLength_ = static_cast<int>(std::clamp(length, h.loop ? Fixed{4} : Fixed{1}, Fixed{640}));
            }
        }

        int n = count - at;
        if (fade_ > 0)
            n = std::min(n, fade_);
        else if (delta != 0)
        {
            const Fixed distance = delta > 0 ? threshold - error_ : threshold + error_;
            n = base::stepsUntil(0, std::max<Fixed>(1, distance), std::abs(delta), n);
        }
        if (! h.loop && fade_ == 0 && ! nearEnd)
            n = base::stepsUntil(cursor_, hi - margin, pitchStep, n);
        float* dst[2] = {out[0] + at, out[1] + at};
        reader.d = cursor_;
        reader.finished = false;
        renderHead(reader, dst, n, scratch);
        cursor_ = reader.d;
        if (fade_ > 0)
        {
            reader.d = incoming_;
            reader.finished = false;
            float* other[2] = {second[0], second[1]};
            renderHead(reader, other, n, scratch);
            incoming_ = reader.d;
            for (int i = 0; i < n; ++i)
            {
                const float phase = static_cast<float>(fadeLength_ - fade_ + i + 1) / static_cast<float>(fadeLength_);
                const float blend = phase * phase * (3.0f - 2.0f * phase);
                dst[0][i] += blend * (other[0][i] - dst[0][i]);
                dst[1][i] += blend * (other[1][i] - dst[1][i]);
            }
            fade_ -= n;
            if (fade_ == 0)
                cursor_ = incoming_;
        }
        error_ += n * delta;
        at += n;
    }

    if (pitch_ != filteredPitch_)
    {
        const double rate = h.buf->sampleRate;
        tone_.setCoefs(dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::LowPass, rate, 0.49 * rate / pitch_, 0.707));
        if (filteredPitch_ <= 1.0)
            tone_.zero();
        filteredPitch_ = pitch_;
    }
    if (pitch_ > 1.0)
        tone_.process(out[0], out[1], count);
    for (int c = 0; c < 2; ++c)
        std::memset(out[c] + count, 0, static_cast<std::size_t>(frames - count) * sizeof(float));
    h.d = clock.d;
    h.finished = clock.finished;
    return h.finished;
}
} // namespace engine::voice::stretch
