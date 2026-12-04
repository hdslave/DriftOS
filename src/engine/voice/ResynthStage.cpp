#include "engine/voice/ResynthStage.h"

#include "engine/Block.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::voice
{
void ResynthStage::prepare(double engineRate) noexcept
{
    rate_ = static_cast<float>(engineRate > 0.0 ? engineRate : 44100.0);
    mode_ = StretchMode::Off;
    tailLen_ = tailPos_ = 0;
    mod_.fill({});
    modulated_ = false;
}

void ResynthStage::exchange(ResynthStage& o) noexcept
{
    std::swap(*this, o); // plain values only (the cloud reads the head's buffer, which moves with the head)
}

void ResynthStage::begin(StretchMode mode, const Head& head) noexcept
{
    mode_ = head.active ? mode : StretchMode::Off;
    if (mode_ == StretchMode::Grain)
    {
        const auto start = static_cast<std::uint32_t>(kernels::indexOf(head.dir > 0 ? head.d : -head.d));
        cloud_.reset((start * 2654435761u) ^ (++notes_ * 40503u));
    }
}

void ResynthStage::setModulation(int knob, const mod::ModValue& v) noexcept
{
    if (knob < 0 || knob >= kGrainKnobs)
        return;
    mod_[static_cast<std::size_t>(knob)] = v;
    modulated_ = false;
    for (const auto& m : mod_)
        modulated_ = modulated_ || m.hasOverride || m.offset01 != 0.0f;
}

grain::Knobs ResynthStage::grainKnobs(const PlaybackParams& note) const noexcept
{
    grain::Knobs k {};
    for (int i = 0; i < grain::kKnobs; ++i)
    {
        const float lo = static_cast<float>(grain::knobMin(i)), span = static_cast<float>(grain::knobMax(i)) - lo;
        float v = note.grain[static_cast<std::size_t>(i)];
        if (modulated_)
        {
            const auto& m = mod_[static_cast<std::size_t>(i)];
            if (m.hasOverride || m.offset01 != 0.0f)
                v = lo + m.apply(std::clamp((v - lo) / span, 0.0f, 1.0f)) * span;
        }
        k[static_cast<std::size_t>(i)] = grain::clampKnob(i, static_cast<int>(std::lround(v)));
    }
    return k;
}

bool ResynthStage::render(Head& head, const PlaybackParams& note, float* const out[2], int n) noexcept
{
    if (n <= 0 || ! head.active)
        return head.finished;
    const double edge0 = kernels::fromFixed(head.stopD - head.d); // frames left to the region's edge (play direction)
    const int got = skipHead(head, n);
    const double edge1 = kernels::fromFixed(head.stopD - head.d);
    if (got < n)
        for (int c = 0; c < 2; ++c)
            std::memset(out[c] + got, 0, static_cast<std::size_t>(n - got) * sizeof(float));
    if (got <= 0)
        return true;
    const Region r = note.region.clamp(head.buf->frames);
    grain::GrainCloud::Block b;
    b.buf = head.buf;
    b.start = r.start;
    b.end = r.end();
    b.ratio = static_cast<float>(kernels::fromFixed(head.step));
    b.sampleRate = rate_;
    b.interp = head.interp;
    b.loop = head.loop;
    b.edge0 = edge0;
    b.edge1 = edge1;
    float g0 = 0.0f, g1 = 0.0f;
    if (cloud_.render(grainKnobs(note), b, out, got, g0, g1))
    {
        const float step = (g1 - g0) / static_cast<float>(got);
        float c = g0;
        for (int j = 0; j < got; ++j)
        {
            c += step;
            out[0][j] *= c;
            out[1][j] *= c;
        }
    }
    return head.finished;
}

void ResynthStage::handOff(Head& head, const PlaybackParams& note, float gain, int fadeFrames) noexcept
{
    // Keep what is left of an earlier tail at the front.
    const int rem = tailLen_ - tailPos_;
    for (int c = 0; c < 2; ++c)
        if (rem > 0 && tailPos_ > 0)
            std::memmove(tail_[c], tail_[c] + tailPos_, static_cast<std::size_t>(rem) * sizeof(float));
    tailPos_ = 0;
    tailLen_ = rem > 0 ? rem : 0;
    const int fade = std::clamp(fadeFrames, 1, kMaxTail);
    if (active() && head.active && gain > 0.0f)
    {
        const int len = std::max(tailLen_, fade);
        for (int c = 0; c < 2; ++c)
            std::memset(tail_[c] + tailLen_, 0, static_cast<std::size_t>(len - tailLen_) * sizeof(float));
        alignas(16) float tmp[2][kBlockFrames];
        float* out[2] = {tmp[0], tmp[1]};
        const float delta = gain / static_cast<float>(fade);
        bool done = false;
        for (int at = 0; at < fade && ! done; at += kBlockFrames)
        {
            const int k = std::min(kBlockFrames, fade - at);
            done = render(head, note, out, k);
            for (int j = 0; j < k; ++j)
            {
                const float g = static_cast<float>(fade - 1 - (at + j)) * delta;
                tail_[0][at + j] += tmp[0][j] * g;
                tail_[1][at + j] += tmp[1][j] * g;
            }
        }
        tailLen_ = len;
    }
    mode_ = StretchMode::Off;
}

void ResynthStage::addTail(float* const tail[2], int n) noexcept
{
    const int m = std::min(n, tailLen_ - tailPos_);
    for (int j = 0; j < m; ++j)
    {
        tail[0][j] += tail_[0][tailPos_ + j];
        tail[1][j] += tail_[1][tailPos_ + j];
    }
    tailPos_ += m;
    if (tailPos_ >= tailLen_)
        tailLen_ = tailPos_ = 0;
}

int ResynthStage::markGrains(float* pos, float* alpha, int max) const noexcept
{
    return mode_ == StretchMode::Grain ? cloud_.grains(pos, alpha, max) : 0;
}

void ResynthStage::marks(ResynthMarks& out, std::int64_t frames) const noexcept
{
    out.count = 0;
    out.head = -1.0f;
    if (mode_ != StretchMode::Grain || frames <= 0)
        return;
    const double scale = 1.0 / static_cast<double>(frames);
    out.head = static_cast<float>(cloud_.head() * scale);
    const int n = cloud_.grains(out.pos.data(), out.level.data(), ResynthMarks::kGrains);
    for (int i = 0; i < n; ++i)
    {
        auto& p = out.pos[static_cast<std::size_t>(i)];
        p = static_cast<float>(static_cast<double>(p) * scale);
    }
    out.count = static_cast<std::uint8_t>(n);
}
} // namespace engine::voice
