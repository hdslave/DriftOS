// Shared send and master processing. The host supplies the active slot order and the processors.
#pragma once

#include "dsp/Ramps.h"
#include "engine/fx/FxSlotState.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace engine::fxbank
{
// A bus's slots in the order they run and in the order asked for. The two differ only while the dip closes: every
// device runs once per block, so two orders cannot be crossfaded.
template <std::size_t N>
struct BusChain
{
    std::array<base::FxSlot, N> running, wanted;
    dsp::MuteSmoother dip;
    std::array<float, base::kBlockFrames> gain; // of the dip over this block

    void setOrder(int samples, const std::array<base::FxSlot, N>& order) noexcept // at once, without the dip
    {
        running = wanted = order;
        dip.prepare(samples, false);
    }
    void reorder(int samples, bool idle, const std::array<base::FxSlot, N>& order) noexcept
    {
        if (idle)
        {
            setOrder(samples, order);
            return;
        }
        wanted = order;
        dip.setMuted(wanted != running);
    }
    // The dip's next block of gains, flat where the fade starts and ends: the fades of the devices' inputs multiply
    // along the chain, and straight ones would add up to a steep one that clicks itself.
    void advanceDip() noexcept
    {
        gain.fill(1.0f);
        auto right = gain;
        dip.process(gain.data(), right.data(), base::kBlockFrames);
        for (auto& g : gain)
            g *= g * (3.0f - 2.0f * g);
    }
    template <bool Master = false, class Bank>
    bool process(Bank& bank, float* l, float* r) noexcept
    {
        bool active = false;
        const bool dipping = dip.state() != dsp::MuteSmoother::Open;
        if (dipping)
            advanceDip();
        const auto fade = [this, l, r]() noexcept {
            for (std::size_t i = 0; i < gain.size(); ++i)
            {
                l[i] *= gain[i];
                r[i] *= gain[i];
            }
        };
        for (const auto address : running)
        {
            const int s = busSlot(address);
            auto& p = bank.slot(s);
            if (! p.idle())
            {
                // Reorder through dry on the master. Fade each input too
                // so a delay cannot record a step when its neighbours change.
                if constexpr (Master)
                    if (dipping)
                    {
                        std::array<float, base::kBlockFrames> dryL, dryR;
                        std::copy_n(l, base::kBlockFrames, dryL.begin());
                        std::copy_n(r, base::kBlockFrames, dryR.begin());
                        fade();
                        if (s == bank.metered_)
                            bank.captureEq(p, l, r);
                        active |= p.process(l, r, bank.ctx_);
                        for (std::size_t i = 0; i < gain.size(); ++i)
                        {
                            const float wet = gain[i];
                            const float dry = 1.0f - wet * wet; // input already faded
                            l[i] = wet * l[i] + dry * dryL[i];
                            r[i] = wet * r[i] + dry * dryR[i];
                        }
                        continue;
                    }
                if (dipping)
                    fade();
                if (s == bank.metered_)
                    bank.captureEq(p, l, r);
                active |= p.process(l, r, bank.ctx_);
            }
        }
        if (dipping)
        {
            if constexpr (! Master)
                fade();
            if (dip.state() == dsp::MuteSmoother::Closed)
            {
                running = wanted;
                dip.setMuted(false);
            }
        }
        return active;
    }
};
} // namespace engine::fxbank
