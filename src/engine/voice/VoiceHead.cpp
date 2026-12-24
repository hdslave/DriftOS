#include "engine/voice/VoiceHead.h"

#include "base/Compiler.h"
#include "base/IntMath.h"
#include "base/simd/F32x4.h"
#include "base/simd/Interpolation.h"
#include "base/simd/Pcm.h"
#include "base/simd/Stream.h"
#include "dsp/BlockOps.h"

#include <algorithm>
#include <cfenv>
#include <cstring>

namespace engine::voice
{
namespace
{
using kernels::kOne;

int channelsOf(const Head& h) noexcept { return h.buf->channels >= 2 ? 2 : 1; }

// std::fegetround() == FE_TONEAREST, asked several times a voice in every block: on the unit one instruction, not a call.
bool usualRounding() noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return base::simd::nearestRounding();
#else
    return std::fegetround() == FE_TONEAREST;
#endif
}

// Frames until d reaches B (d < B), at most cap; 0 when d >= B. (boundary − d + step − 1) / step, held to cap: a
// 64-bit division only in the block the range ends in (base/IntMath.h).
int framesUntil(Fixed d, Fixed boundary, Fixed step, int cap) noexcept
{
    return base::stepsUntil(d, boundary, step, cap);
}

void setGeometry(Head& h, const Region& r) noexcept
{
    const std::int64_t frames = h.buf->frames, end = r.end();
    const std::int64_t length = end - r.loopStart;
    h.loop = r.loop && (! h.stockLoop || length >= 128);
    h.loopLen = length * kOne;
    std::int64_t preroll;
    if (h.dir > 0)
    {
        h.startD = r.start * kOne;
        h.stopD = end * kOne;
        h.loopEndD = end * kOne;
        preroll = r.loopStart;
    }
    else
    {
        h.startD = (1 - end) * kOne;
        h.stopD = (1 - r.start) * kOne;
        const auto reverseStart = h.stockLoop || h.mirroredLoop ? r.start : r.loopStart;
        h.loopEndD = (1 - reverseStart) * kOne;
        preroll = frames - (reverseStart + length);
    }
    const std::int64_t x = length / 2 < kSeamFrames ? length / 2 : kSeamFrames;
    h.xfade = r.printedPhrase || h.stockLoop ? 0 : x * kOne;
    h.xfadeSilent = preroll < x;
}

void wrapLoop(Head& h) noexcept
{
    if (h.d >= h.loopEndD)
    {
        const Fixed base = h.loopEndD - h.loopLen;
        h.d = base + base::modNear(h.d - base, h.loopLen); // (h.d − base) % h.loopLen: a pass on, one subtraction
    }
}

// The interpolator `kind` over float channels src (srcFrames frames, `pad` readable zero frames on each side) at
// pos / step: m frames into o[c].
void interpolate(InterpolatorKind kind, const float* const* src, int ch, std::int64_t srcFrames, int pad, Fixed pos,
                 Fixed step, bool unpitched, int dir, float* const o[2], int m) noexcept
{
    float* d[2] = {o[0], o[1]};
    switch (kind)
    {
        case InterpolatorKind::Sinc16: kernels::sinc16Checked(src, ch, srcFrames, pad, pos, step, d, m); break;
        case InterpolatorKind::Linear:
            if (unpitched)
                kernels::copy(src, ch, kernels::indexOf(pos), dir, d, m); // x0 + 0·(x1 − x0) is x0
            else
                kernels::vector::linear(src, ch, pos, step, d, m);
            break;
        case InterpolatorKind::Hermite4:
            if (unpitched)
                kernels::copy(src, ch, kernels::indexOf(pos), dir, d, m); // unpitched: the common drum case
            else
                kernels::hermite4(src, ch, pos, step, d, m);
            break;
    }
}

// The taps an interpolator reads around a position's index: [index + lo, index + hi].
struct TapSpan
{
    int lo, hi;
};
TapSpan tapsOf(InterpolatorKind kind, bool unpitched) noexcept
{
    if (kind == InterpolatorKind::Sinc16)
        return {-(kernels::kSincTaps / 2 - 1), kernels::kSincTaps / 2};
    if (kind == InterpolatorKind::Linear)
        return unpitched ? TapSpan {0, 0} : TapSpan {0, 1};
    return unpitched ? TapSpan {0, 0} : TapSpan {-1, 2};
}

// An int16 or packed 24-bit buffer (16- / 24-bit sample memory): the frames the kernel reads are converted to float
// into a stack window first, then the same kernel runs on the window with the position moved by whole frames (its
// fraction, and so every weight, unchanged). Either → float is exact and the window reads 0 outside the sample as the
// float buffer's padding does, so the output is bit-identical to a float buffer's. A pass covers at most kWindow
// source frames: very fast rates take several passes.
constexpr int kWindow = 512;

void readConverted(const SampleBuffer& b, int ch, InterpolatorKind interp, Fixed pos, Fixed step, bool unpitched,
                   int dir, float* const o[2], int m) noexcept
{
    if (unpitched && dir > 0) // a forward copy converts straight into the output
    {
        for (int c = 0; c < ch; ++c)
            dsp::readFrames(b, c, kernels::indexOf(pos), m, o[c]);
        return;
    }
    const TapSpan taps = tapsOf(interp, unpitched);
    const Fixed magnitude = step < 0 ? -step : step;
    const std::int64_t room = kWindow - (taps.hi - taps.lo) - 2; // index span one pass may cover
    // (k − 1)·|step| ≤ room frames: 1 + room / |step| of them, of which at most m are asked for. Held to m, that
    // is m itself at every rate but the very fast ones, without the 64-bit division (base/IntMath.h).
    const Fixed perPass = base::stepsWithin(room * kOne, magnitude, m);
    alignas(16) float window[2][kWindow];
    const float* src[2] = {window[0], window[1]};
    for (int done = 0; done < m;)
    {
        const int k = static_cast<int>(perPass < m - done ? perPass : m - done);
        const Fixed last = pos + static_cast<Fixed>(k - 1) * step;
        const std::int64_t first = kernels::indexOf(step > 0 ? pos : last) + taps.lo;
        const int len = static_cast<int>(kernels::indexOf(step > 0 ? last : pos) + taps.hi - first + 1);
        for (int c = 0; c < ch; ++c)
            dsp::readFrames(b, c, first, len, window[c]);
        float* dst[2] = {o[0] + done, o[1] + done};
        interpolate(interp, src, ch, len, 0, pos - first * kOne, step, unpitched, dir, dst, k);
        pos += static_cast<Fixed>(k) * step;
        done += k;
    }
}

// m frames read at direction-normalised position d into out[c] + offset.
Fixed readAt(const Head& h, Fixed d, float* const out[2], int offset, int m, LayerRead* layer = nullptr) noexcept
{
    if (m <= 0)
        return d;
    const Fixed pos = h.dir > 0 ? d : -d;
    const Fixed step = h.dir > 0 ? h.step : -h.step;
    float* o[2] = {out[0] + offset, out[1] + offset};
    // A stock return to unity can settle the phase during the read. Leave
    // that path, plain copies and the crossfade's partial reads alone.
    const bool share = layer != nullptr && m == kBlockFrames && h.step != kOne;
    if (share && layer->buffer == h.buf && layer->pos == pos && layer->step == step &&
        layer->stock == h.stock && layer->interp == h.interp)
    {
        std::memcpy(o[0], layer->raw.l, sizeof(layer->raw.l));
        if (channelsOf(h) == 2)
            std::memcpy(o[1], layer->raw.r, sizeof(layer->raw.r));
        return d + m * h.step;
    }
    Fixed next;
    if (h.stock)
    {
        next = readStockFrames(*h.buf, pos, step, o, m);
        if (h.dir < 0)
            next = -next;
    }
    else
    {
        readFrames(h.buf, pos, step, h.interp, o, m);
        next = d + m * h.step;
    }
    if (share)
    {
        layer->buffer = h.buf;
        layer->pos = pos;
        layer->step = step;
        layer->stock = h.stock;
        layer->interp = h.interp;
        std::memcpy(layer->raw.l, o[0], sizeof(layer->raw.l));
        if (channelsOf(h) == 2)
            std::memcpy(layer->raw.r, o[1], sizeof(layer->raw.r));
    }
    return next;
}

// The seam: outgoing at d, crossfaded into its continuation one loop length earlier (or into silence).
Fixed readSeam(const Head& h, float* const out[2], float* const scratch[2], int offset, int m) noexcept
{
    const Fixed next = readAt(h, h.d, out, offset, m);
    const Fixed zone = h.loopEndD - h.xfade;
    const float w0 = static_cast<float>(base::toDouble(h.d - zone) / base::toDouble(h.xfade));
    const float dw = static_cast<float>(base::toDouble(h.step) / base::toDouble(h.xfade));
    const int ch = channelsOf(h);
    if (h.xfadeSilent)
    {
        for (int c = 0; c < ch; ++c)
        {
            float* o = out[c] + offset;
            for (int j = 0; j < m; ++j)
                o[j] *= 1.0f - (w0 + static_cast<float>(j) * dw);
        }
        return next;
    }
    readAt(h, h.d - h.loopLen, scratch, 0, m);
    for (int c = 0; c < ch; ++c)
    {
        float* o = out[c] + offset;
        const float* in = scratch[c];
        for (int j = 0; j < m; ++j)
            o[j] += (w0 + static_cast<float>(j) * dw) * (in[j] - o[j]);
    }
    return next;
}

// With silent preroll the seam changes only the gain. Split the read at the actual wrap so the
// taps still come from the original buffer. Leave a second seam or a live crossfade to renderHead.
APP_COLD APP_NOINLINE bool readFadedLoop(Head& h, float* const out[2]) noexcept
{
    const auto advance = kBlockFrames * h.step;
    const auto zone = h.loopEndD - h.xfade;
    if (! h.loop || ! h.xfadeSilent || h.xfade != kSeamFrames * kOne || h.d >= h.loopEndD ||
        h.loopLen - h.xfade < advance || h.buf->format != dsp::SampleFormat::Int16)
        return false;
    const auto* view = h.buf->stereoView.load(std::memory_order_acquire);
    if (view == nullptr)
        return false;
    const float* src[2] = {view, view + dsp::viewStride(h.buf->frames)};

    // Find the first frame at or beyond each boundary in Q32.32. Six comparisons instead of
    // a 64-bit division on the Cortex-A9. Equality at the end still wraps the next cursor.
    static_assert((kBlockFrames & (kBlockFrames - 1)) == 0);
    const auto framesBefore = [&](Fixed boundary) noexcept {
        if (h.d >= boundary)
            return 0;
        if (h.d + advance <= boundary)
            return kBlockFrames;
        int before = 0;
        for (int bit = kBlockFrames / 2; bit != 0; bit >>= 1)
            if (h.d + (before + bit) * h.step < boundary)
                before += bit;
        return before + 1;
    };
    const int end = framesBefore(h.loopEndD);
    const int start = framesBefore(zone);
    // Keep hermiteBlock specialized for full blocks. A wrap inside this block needs two
    // ordinary Hermite spans.
    if (end == kBlockFrames)
        kernels::vector::hermiteBlock(src, h.d, h.step, out, kBlockFrames, nullptr);
    else
    {
        kernels::vector::hermite4(src, 2, h.d, h.step, out, end);
        float* dst[2] = {out[0] + end, out[1] + end};
        kernels::vector::hermite4(src, 2, h.d + end * h.step - h.loopLen, h.step, dst, kBlockFrames - end);
    }
    if (start < end)
    {
        // Match readSeam's first fractional position and per-frame rounding.
        constexpr double length = static_cast<double>(kSeamFrames * kOne);
        const float w0 = static_cast<float>(base::toDouble(h.d + start * h.step - zone) / length);
        const float dw = static_cast<float>(base::toDouble(h.step) / length);
        for (int i = start; i < end; ++i)
        {
            const float fade = 1.0f - (w0 + static_cast<float>(i - start) * dw);
            out[0][i] *= fade;
            out[1][i] *= fade;
        }
    }
    h.d += advance;
    if (h.d >= h.loopEndD)
        h.d -= h.loopLen;
    return true;
}

} // namespace

void readFrames(const SampleBuffer* buf, Fixed pos, Fixed step, InterpolatorKind interp, float* const out[2],
                int m) noexcept
{
    const int ch = buf->channels >= 2 ? 2 : 1;
    const int dir = step < 0 ? -1 : 1;
    const bool unpitched = (interp == InterpolatorKind::Hermite4 || interp == InterpolatorKind::Linear)
                           && (step == kOne || step == -kOne)
                           && static_cast<std::uint32_t>(pos) == 0; // a whole frame at rate ±1: the drum case
    if (buf->format != dsp::SampleFormat::Float32)
    {
        // The prepared pair has the same zero padding as the packed data.
        // Partial reads at retriggers and fades can use it directly too.
        if (interp == InterpolatorKind::Hermite4 && buf->format == dsp::SampleFormat::Int16 && ch == 2)
        {
            if (const auto* view = buf->stereoView.load(std::memory_order_acquire))
            {
                const float* src[2] = {view, view + dsp::viewStride(buf->frames)};
                interpolate(interp, src, ch, buf->frames, SampleBuffer::pad, pos, step, unpitched, dir, out, m);
                return;
            }
        }
        readConverted(*buf, ch, interp, pos, step, unpitched, dir, out, m);
        return;
    }
    const float* src[2] = {buf->floats(0), buf->floats(1)};
    interpolate(interp, src, ch, buf->frames, SampleBuffer::pad, pos, step, unpitched, dir, out, m);
}

void beginHead(Head& h, const SampleBuffer* buf, const Region& region, Fixed step, InterpolatorKind interp,
               const StockPlayback* carried, bool stockLoop) noexcept
{
    endHead(h);
    h.clear();
    if (buf == nullptr || buf->frames <= 0 || step <= 0)
        return;
    const Region r = region.clamp(buf->frames);
    if (r.length <= 0)
        return;
    dsp::retain(buf);
    h.buf = buf;
    h.dir = r.reverse ? -1 : 1;
    h.step = step;
    h.interp = interp;
    h.stock = carried != nullptr;
    h.stockLoop = stockLoop;
    setGeometry(h, r);
    h.padLastFrame = r.printedPhrase;
    h.d = h.dir > 0 ? (r.start + std::clamp<std::int64_t>(r.initialOffset, 0, r.length - 1)) * kOne
                    : (1 - r.end()) * kOne;
    if (h.stock)
    {
        h.stockState = *carried;
        // Forward advances once before reading; reverse starts at the region's end boundary.
        h.d += carried->phase + (h.dir > 0 ? step : -kOne);
    }
    h.active = true;
}

void setHeadRegion(Head& h, const Region& region) noexcept
{
    if (! h.active)
        return;
    const Region r = region.clamp(h.buf->frames);
    if (r.reverse != (h.dir < 0))
    {
        h.dir = -h.dir;
        h.d = -h.d;
        h.mirroredLoop = r.reverse;
    }
    setGeometry(h, r);
}

void endHead(Head& h) noexcept
{
    if (h.buf != nullptr)
        dsp::release(h.buf);
    h.buf = nullptr;
    h.active = false;
    h.fadeLeft = 0;
}

void fadeHead(Head& h, int frames) noexcept
{
    if (! h.active)
        return;
    frames = frames < 1 ? 1 : frames;
    if (h.fadeLeft > 0 && h.fadeLeft <= frames)
        return;
    h.fadeLeft = frames; // h.gain is the current gain (kept up to date while fading)
    h.delta = h.gain / static_cast<float>(frames);
}

void glideHead(Head& h, float gain) noexcept
{
    if (! h.active || h.fading())
        return;
    h.glideTo = gain;
    h.glideLeft = kBlockFrames;
    h.delta = (gain - h.gain) / static_cast<float>(kBlockFrames);
}

bool readHeadSpan(const Head& h, Fixed& cursor, const float* out[2], int n, float* const converted[2]) noexcept
{
    // Match readFrames' whole-frame copy path. Keep interpolation, reverse playback,
    // loop seams and zero padding in renderHead.
    if (h.stock || h.dir != 1 || n <= 0 || ! h.active || h.finished || ! h.buf || h.step != kOne || cursor < 0 ||
        static_cast<std::uint32_t>(cursor) != 0
        || (h.interp != InterpolatorKind::Hermite4 && h.interp != InterpolatorKind::Linear))
        return false;
    // A printed loop already contains its seam. Only the degenerate one-frame loop needs the block reader.
    if (h.loop && h.loopLen <= kOne)
        return false;
    const Fixed limit = h.loop ? h.loopEndD - h.xfade : h.stopD;
    if (limit - cursor < n * kOne)
        return false;

    const auto start = kernels::indexOf(cursor);
    if (h.buf->format == dsp::SampleFormat::Float32)
    {
        out[0] = h.buf->floats(0) + start;
        out[1] = channelsOf(h) == 2 ? h.buf->floats(1) + start : out[0];
    }
    else
    {
        // Convert the entire pull once, including pulls spanning multiple output blocks.
        dsp::readFrames(*h.buf, 0, start, n, converted[0]);
        out[0] = converted[0];
        out[1] = out[0];
        if (channelsOf(h) == 2)
        {
            dsp::readFrames(*h.buf, 1, start, n, converted[1]);
            out[1] = converted[1];
        }
    }
    cursor += n * kOne;
    if (h.loop && cursor == h.loopEndD)
        cursor -= h.loopLen; // the next pull starts in this phrase, even when another follows it in the WAV
    return true;
}

namespace
{
// The whole number of steps in `offset`, or −1. Up to 2^15 steps of at most 2^33 are exact in a double, so an exact
// multiple divides to its integer (no 64-bit division, which is a library routine on the unit).
int wholeSteps(Fixed offset, Fixed step) noexcept
{
    const auto n = static_cast<int>(base::toDouble(offset) / base::toDouble(step));
    return n * step == offset ? n : -1;
}

// `count` frames of both channels. Spans between notes are short: a library call each would cost more than the copy.
APP_ALWAYS_INLINE void copyFrames(const float* l, const float* r, float* toL, float* toR, int count) noexcept
{
    using base::simd::F32x4;
    if (count < 4)
    {
        for (int i = 0; i < count; ++i)
        {
            toL[i] = l[i];
            toR[i] = r[i];
        }
        return;
    }
    const auto four = [](const float*& from, float*& to) {
        F32x4::load(from).store(to);
        from += 4;
        to += 4;
    };
    const int rest = count & 3;
    count >>= 2;
    using base::simd::loadNext, base::simd::storeNext;
    for (; count >= 4; count -= 4)
    {
        APP_PREFETCH_AHEAD(l, 128);
        APP_PREFETCH_AHEAD(l, 160);
        APP_PREFETCH_AHEAD(r, 128);
        APP_PREFETCH_AHEAD(r, 160);
        storeNext(toL, loadNext(l)), storeNext(toL, loadNext(l));
        storeNext(toR, loadNext(r)), storeNext(toR, loadNext(r));
    }
    for (; count >= 2; count -= 2)
        storeNext(toL, loadNext(l)), storeNext(toR, loadNext(r));
    for (; count > 0; --count)
        four(l, toL), four(r, toR);
    if (rest != 0) // the last four frames, some of them again
    {
        F32x4::load(l + rest - 4).store(toL + rest - 4);
        F32x4::load(r + rest - 4).store(toR + rest - 4);
    }
}

// Whether `h` reads its next `count` frames plainly, with one interpolator and no boundary or seam in them. The taps
// are exact multiples of 2^−15 under the usual rounding mode, so no intermediate can be subnormal and a vector and a
// scalar read agree.
bool plainSpan(const Head& h, int count) noexcept
{
    if (! h.active || h.finished || h.stock || h.dir != 1 ||
        (h.interp != InterpolatorKind::Hermite4 && h.interp != InterpolatorKind::Linear) || h.step <= 0 ||
        h.step == kOne || h.step > 2 * kOne || h.d < 0 || h.buf == nullptr ||
        h.buf->format != dsp::SampleFormat::Int16 || h.buf->channels != 2 || count <= 0 || count > kBlockFrames)
        return false;
    return (h.loop ? h.loopEndD - h.xfade : h.stopD) - h.d > count * h.step;
}
} // namespace

void ReplayWindow::take(Head& h, float* const out[2], int count) noexcept
{
    copyFrames(data[0] + next, data[1] + next, out[0], out[1], count);
    next += count;
    h.d = at += count * step;
}

bool ReplayWindow::read(const Head& h, float* const out[2], int count) noexcept
{
    if (h.d == h.startD) // an attack: the run starts over unless it is this note's
    {
        if (holds(h))
            rewind();
        else
        {
            buffer = h.buf;
            at = start = h.startD;
            step = h.step;
            interp = h.interp;
            size = next = 0;
            left = unrepeated == kUnrepeated && ! h.loop; // a loop plays again by itself
            unrepeated += unrepeated < kUnrepeated;
        }
    }
    else if (left)
        return false;
    else if (! holds(h)) // the pitch moved during the note
    {
        left = true;
        return false;
    }
    else if (h.d != at) // read elsewhere meanwhile, or a loop's wrap
    {
        const auto offset = h.d - start;
        const int n = offset > 0 && offset <= size * step ? wholeSteps(offset, step) : -1;
        if (n < 0)
        {
            left = true;
            return false;
        }
        next = n;
        at = h.d;
    }
    if (next + count > size)
        return false;
    copyFrames(data[0] + next, data[1] + next, out[0], out[1], count);
    next += count;
    at += count * step;
    return true;
}

void ReplayWindow::append(const float* const out[2], int count) noexcept
{
    if (left)
        return;
    if (next > kFrames - count)
    {
        left = true;
        return;
    }
    copyFrames(out[0], out[1], data[0] + next, data[1] + next, count);
    next += count;
    at += count * step;
    size = next; // read() had no more to give
}

int ReplayWindow::find(const Head& h, int count) const noexcept
{
    const auto offset = h.d - start;
    if (! holds(h) || size < count || offset < 0 || offset > (size - count) * step)
        return -1;
    return wholeSteps(offset, step);
}

bool readReplayRange(Head& h, float* const out[2], int count, ReplayWindow& replay) noexcept
{
    if (! usualRounding())
        return false;
    if (h.d == replay.start && replay.holds(h)) // played again
        replay.rewind();
    if (replay.ready(h, count))
    {
        replay.take(h, out, count);
        return true;
    }
    if (replay.passed(h) || ! plainSpan(h, count))
        return false;
    if (! replay.read(h, out, count))
    {
        readFrames(h.buf, h.d, h.step, h.interp, out, count);
        replay.append(out, count);
    }
    h.d += count * h.step;
    return true;
}

bool findReplayRange(Head& h, const float* out[2], int count, const ReplayWindow& replay) noexcept
{
    if (! replay.holds(h) || ! plainSpan(h, count) || ! usualRounding())
        return false;
    const int from = replay.find(h, count);
    if (from < 0)
        return false;
    out[0] = replay.data[0] + from;
    out[1] = replay.data[1] + from;
    h.d += count * h.step;
    return true;
}

bool copyReplayRange(Head& h, float* const out[2], int count, const ReplayWindow& replay) noexcept
{
    const float* from[2];
    if (! findReplayRange(h, from, count, replay))
        return false;
    copyFrames(from[0], from[1], out[0], out[1], count);
    return true;
}

bool readHermiteBlock(Head& h, float* const out[2], kernels::HermiteCycle* cycle, ReplayWindow* replay) noexcept
{
    if (! h.active || h.finished || h.stock || h.interp != InterpolatorKind::Hermite4 || h.dir != 1 ||
        h.step <= 0 || h.step == kOne || h.step > 2 * kOne || h.d < 0 || h.buf == nullptr || h.buf->channels != 2)
        return false;
    const Fixed limit = h.loop ? h.loopEndD - h.xfade : h.stopD;
    const Fixed advance = h.step * kBlockFrames;
    // Both forward positions are nonnegative. A head already at or past the boundary
    // also has at most one block left, without adding advance to a possibly large cursor.
    if (limit - h.d <= advance)
        return readFadedLoop(h, out);

    const auto& b = *h.buf;
    if (b.format == dsp::SampleFormat::Float32)
    {
        const float* src[2] = {b.floats(0), b.floats(1)};
        kernels::vector::hermiteBlock(src, h.d, h.step, out, kBlockFrames, cycle);
    }
    else if (b.format == dsp::SampleFormat::Int16)
    {
        // Only packed reads under the usual rounding mode populate the window (plainSpan).
        if (replay != nullptr && (replay->passed(h) || ! usualRounding()))
            replay = nullptr;
        if (replay != nullptr && replay->read(h, out))
        {
            h.d += advance;
            return true;
        }
        if (const auto* view = b.stereoView.load(std::memory_order_acquire))
        {
            const float* src[2] = {view, view + dsp::viewStride(b.frames)};
            kernels::vector::hermiteBlock(src, h.d, h.step, out, kBlockFrames, cycle);
            if (replay != nullptr)
                replay->append(out);
            h.d += advance;
            return true;
        }
        // Convert each channel's contiguous tap window once. The low word of the cursor is unchanged.
        // At most two source frames per output plus four taps, including the buffer's zero padding.
        constexpr int capacity = 2 * kBlockFrames + 4;
        alignas(16) float window[2][capacity];
        const auto first = kernels::indexOf(h.d) - 1;
        const auto last = kernels::indexOf(h.d + advance - h.step) + 2;
        const int count = static_cast<int>(last - first + 1);
        for (int c = 0; c < 2; ++c)
        {
            const auto* input = b.int16s(c) + first;
            for (int i = base::simd::readS16(input, count, window[c]); i < count; ++i)
                window[c][i] = dsp::toFloat(input[i]);
        }
        const float* src[2] = {window[0], window[1]};
        kernels::vector::hermiteBlock(src, h.d - first * kOne, h.step, out, kBlockFrames, cycle);
        if (replay != nullptr)
            replay->append(out);
    }
    else
        return false;
    h.d += advance;
    return true;
}

void renderHead(Head& h, float* const out[2], int n, float* const scratch[2], LayerRead* layer) noexcept
{
    int k = 0;
    while (k < n && h.active)
    {
        int m;
        if (h.loop)
        {
            wrapLoop(h);
            const Fixed zone = h.loopEndD - h.xfade;
            if (h.xfade > 0 && h.d >= zone)
            {
                m = framesUntil(h.d, h.loopEndD, h.step, n - k);
                h.d = readSeam(h, out, scratch, k, m);
            }
            else
            {
                m = framesUntil(h.d, zone, h.step, n - k);
                h.d = readAt(h, h.d, out, k, m, layer);
            }
            k += m;
            wrapLoop(h);
        }
        else
        {
            m = framesUntil(h.d, h.stopD, h.step, n - k);
            if (m == 0)
            {
                if (h.padLastFrame)
                {
                    readAt(h, h.stopD - kOne, out, k++, 1);
                    h.padLastFrame = false;
                }
                h.finished = true;
                break;
            }
            h.d = readAt(h, h.d, out, k, m, layer);
            k += m;
            if (h.d >= h.stopD && ! h.padLastFrame)
            {
                h.finished = true;
                break;
            }
        }
    }
    if (h.stock && k > 0)
    {
        h.stockState.phase = static_cast<std::uint32_t>(h.d - h.step);
        h.stockState.tone(out, k, channelsOf(h), h.step);
    }
    const bool mono = h.buf == nullptr || channelsOf(h) == 1;
    if (k < n)
    {
        std::memset(out[0] + k, 0, static_cast<std::size_t>(n - k) * sizeof(float));
        if (! mono)
            std::memset(out[1] + k, 0, static_cast<std::size_t>(n - k) * sizeof(float));
    }
    if (mono)
        std::memcpy(out[1], out[0], static_cast<std::size_t>(n) * sizeof(float));
}

int skipHead(Head& h, int n) noexcept
{
    if (! h.active || n <= 0)
        return 0;
    if (h.loop)
    {
        wrapLoop(h);
        h.d += n * h.step;
        wrapLoop(h);
        return n;
    }
    const int m = framesUntil(h.d, h.stopD, h.step, n);
    h.d += m * h.step;
    if (h.d >= h.stopD)
        h.finished = true;
    return m;
}

namespace
{
using base::simd::F32x4;

// Calls `four` with the gains of frames j … j + 3 and `one` for each frame left over. Frame j of a fade with
// `left` frames to go plays at (left − 1 − j)·delta. The counts are whole numbers far below 2^24, so stepping
// four lanes down together is exact and every frame gets the same gain, rounded once, in either form.
template <class Four, class One>
APP_ALWAYS_INLINE void forFadeGains(int left, float delta, int frames, Four four, One one) noexcept
{
    const float top = static_cast<float>(left - 1);
    int j = 0;
    if (frames >= 4)
    {
        const F32x4 scale = F32x4::splat(delta), step = F32x4::splat(4.0f);
        F32x4 count = F32x4::splat(top) - F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
        for (; j + 4 <= frames; j += 4, count = count - step)
            four(j, count * scale);
    }
    for (; j < frames; ++j)
        one(j, (top - static_cast<float>(j)) * delta);
}
} // namespace

void applyGain(Head& h, float* const out[2], int n) noexcept
{
    if (h.fadeLeft > 0)
    {
        const int m = h.fadeLeft < n ? h.fadeLeft : n;
        const float dg = h.delta;
        float* const l = out[0];
        float* const r = out[1];
        forFadeGains(
            h.fadeLeft, dg, m,
            [&](int j, F32x4 gain) {
                (F32x4::load(l + j) * gain).store(l + j);
                (F32x4::load(r + j) * gain).store(r + j);
            },
            [&](int j, float gain) {
                l[j] *= gain;
                r[j] *= gain;
            });
        if (m < n)
            for (float* o : {l, r})
                std::memset(o + m, 0, static_cast<std::size_t>(n - m) * sizeof(float));
        h.fadeLeft -= m;
        h.gain = static_cast<float>(h.fadeLeft) * dg;
        if (h.fadeLeft == 0)
            endHead(h);
        return;
    }
    int from = 0;
    if (h.glideLeft > 0)
    {
        from = std::min(n, h.glideLeft);
        for (int c = 0; c < 2; ++c)
            for (int j = 0; j < from; ++j)
                out[c][j] *= h.gain + static_cast<float>(j + 1) * h.delta;
        h.glideLeft -= from;
        h.gain = h.glideLeft > 0 ? h.gain + static_cast<float>(from) * h.delta : h.glideTo;
    }
    if (h.gain != 1.0f)
        for (int c = 0; c < 2; ++c)
            dsp::scale(out[c] + from, out[c] + from, h.gain, n - from);
}

void addWithGain(Head& h, float* const dst[2], const float* const src[2], int n) noexcept
{
    if (h.fadeLeft <= 0)
    {
        const float g = h.gain;
        for (int c = 0; c < 2; ++c)
            for (int j = 0; j < n; ++j)
                dst[c][j] += src[c][j] * g;
        return;
    }
    const int m = h.fadeLeft < n ? h.fadeLeft : n;
    const float dg = h.delta;
    float* const dl = dst[0];
    float* const dr = dst[1];
    const float* const sl = src[0];
    const float* const sr = src[1];
    forFadeGains(
        h.fadeLeft, dg, m,
        [&](int j, F32x4 gain) {
            (F32x4::load(dl + j) + F32x4::load(sl + j) * gain).store(dl + j);
            (F32x4::load(dr + j) + F32x4::load(sr + j) * gain).store(dr + j);
        },
        [&](int j, float gain) {
            dl[j] += sl[j] * gain;
            dr[j] += sr[j] * gain;
        });
    h.fadeLeft -= m;
    h.gain = static_cast<float>(h.fadeLeft) * dg;
    if (h.fadeLeft == 0)
        endHead(h);
}
} // namespace engine::voice
