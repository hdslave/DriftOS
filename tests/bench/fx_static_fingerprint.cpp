// Same-toolchain A/B fingerprint of static processing at every registered slot kind.
// Compare the output of two builds to detect a change to their steady-state sound.
#include "base/os/Fpu.h"
#include "fx/FxProcessor.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>

int main()
{
    const base::os::ScopedDenormalsOff ftz;
    constexpr int n=base::kBlockFrames;
    for (const auto& d: fx::EffectRegistry::builtin().all())
    {
        if (d.id == "plugin") continue;
        for (const auto kind: {fx::SlotKind::Insert,fx::SlotKind::Send,fx::SlotKind::Master})
        {
            if (!fx::allows(d.slots,kind)) continue;
            for (double fs: {44100.0,48000.0}) for (float setting: {0.0f,0.37f,0.78f,1.0f})
            {
                const fx::EffectDescriptor* list[]={&d};
                fx::FxProcessor p;
                p.build(kind,list);
                if (!p.prepare(fs,n)) return 2;
                for (int k=0;k<base::kEffectKnobs;++k)
                    if(!d.params[static_cast<std::size_t>(k)].empty()) p.setParam(0,k,setting);
                p.requestType(0);
                fx::ProcessContext ctx{fs,120.0,true,1,{},0};ctx.triggerOffset.fill(-1);ctx.triggerOffset[0]=7;
                std::uint32_t rng=0x3b7c2a12u;
                std::uint64_t hash=1469598103934665603ull;
                alignas(16) float l[n],r[n];
                for (int b=0;b<256;++b)
                {
                    for(int i=0;i<n;++i) {
                        rng=rng*1664525u+1013904223u;l[i]=static_cast<float>(rng>>8)*(0.5f/16777216.0f)-0.25f;
                        rng=rng*1664525u+1013904223u;r[i]=static_cast<float>(rng>>8)*(0.5f/16777216.0f)-0.25f;
                    }
                    p.process(l,r,ctx);
                    for(int i=0;i<n;++i) {
                        if(!std::isfinite(l[i])||!std::isfinite(r[i])) return 3;
                        hash=(hash^std::bit_cast<std::uint32_t>(l[i]))*1099511628211ull;
                        hash=(hash^std::bit_cast<std::uint32_t>(r[i]))*1099511628211ull;
                    }
                }
                std::printf("%.*s %d %.0f %.2f %016llx\n",static_cast<int>(d.id.size()),d.id.data(),static_cast<int>(kind),fs,static_cast<double>(setting),static_cast<unsigned long long>(hash));
            }
        }
    }
}
