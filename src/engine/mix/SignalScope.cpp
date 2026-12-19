#include "engine/mix/SignalScope.h"

#include "base/simd/F32x4.h"

#include <algorithm>

namespace engine::mix
{
namespace
{
using Trace = std::array<float, static_cast<std::size_t>(ScopeChunk::kFrames)>;

void copied(const float* x, Trace& out) noexcept
{
    if (x != nullptr)
        std::copy_n(x, out.size(), out.data());
    else
        out.fill(0.0f);
}
void picked(SignalScope::Stereo s, int channel, Trace& out) noexcept
{
    if (channel == static_cast<int>(ScopeChannel::Left))
        return copied(s.l, out);
    if (channel == static_cast<int>(ScopeChannel::Right))
        return copied(s.r, out);
    if (s.l == nullptr || s.r == nullptr)
    {
        const auto* x = s.l != nullptr ? s.l : s.r;
        if (x == nullptr)
            return out.fill(0.0f);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = x[i] * 0.5f;
        return;
    }
    using base::simd::F32x4;
    static_assert(ScopeChunk::kFrames % 4 == 0);
    for (int i = 0; i < ScopeChunk::kFrames; i += 4)
        ((F32x4::load(s.l + i) + F32x4::load(s.r + i)) * 0.5f).store(out.data() + i);
}
} // namespace

void SignalScope::prepare() noexcept // rt-ok: message thread
{
    active_ = lost_ = false;
    chunks_.releaseOwnership(); // another audio thread may follow
    ++take_;
}

void SignalScope::set(std::uint8_t& field, int value) noexcept
{
    const auto v = static_cast<std::uint8_t>(value);
    if (field == v)
        return;
    field = v;
    ++take_;
}

void SignalScope::setField(ScopeField f, float v) noexcept
{
    const int whole = static_cast<int>(v + (v < 0.0f ? -0.5f : 0.5f));
    switch (f)
    {
    case ScopeField::Active:
        if ((v >= 0.5f) != active_)
            ++take_;
        active_ = v >= 0.5f;
        break;
    case ScopeField::First: set(first_, std::clamp(whole, 0, kMeterSources - 1)); break;
    case ScopeField::Second:
        set(second_, whole < 0 ? static_cast<int>(ScopeChunk::kOff) : std::min(whole, kMeterSources - 1));
        break;
    case ScopeField::Channel: set(channel_, std::clamp(whole, 0, static_cast<int>(ScopeChannel::Count) - 1)); break;
    case ScopeField::Count: break;
    }
}

void SignalScope::process(Stereo first, Stereo second) noexcept
{
    if (! active_)
        return;
    if (lost_)
        ++take_;
    lost_ = ! chunks_.pushWith([&](ScopeChunk& chunk) noexcept {
        chunk.take = take_;
        chunk.first = first_;
        chunk.second = second_;
        chunk.channel = channel_;
        if (paired())
        {
            picked(first, channel_, chunk.a);
            picked(second, channel_, chunk.b);
        }
        else
        {
            copied(first.l, chunk.a);
            copied(first.r, chunk.b);
        }
    });
}
} // namespace engine::mix
