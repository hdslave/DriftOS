#include "fx/EffectRegistry.h"

#include "fx/effects/Effects.h"

namespace fx
{
EffectRegistry& EffectRegistry::builtin()
{
    static EffectRegistry registry = []
    {
        EffectRegistry r;
        r.add(effects::kChorusEffect);
        r.add(effects::kCompressorEffect);
        r.add(effects::kDistortionEffect);
        r.add(effects::kDuckerEffect);
        r.add(effects::kFlangerEffect);
        r.add(effects::kGainTestEffect);
        r.add(effects::kInsertDelayEffect);
        r.add(effects::kLoFiEffect);
        r.add(effects::kMultiModeFilterEffect);
        r.add(effects::kNoneEffect);
        r.add(effects::kParametricEqEffect);
        r.add(effects::kPhaserEffect);
        r.add(effects::kPingPongEffect);
        r.add(effects::kPluginEffect);
        r.add(effects::kReverbEffect);
        r.add(effects::kSendDelayEffect);
        r.add(effects::kVintagePitchEffect);
        r.add(effects::kRingModEffect);
        r.add(effects::kTremoloEffect);
        r.add(effects::kAutoPanEffect);
        r.add(effects::kAutoWahEffect);
        r.add(effects::kLimiterEffect);
        r.add(effects::kChannelEqEffect);
        r.add(effects::kParamEqEffect);
        r.add(effects::kTransientEffect);
        r.add(effects::kTapeEchoEffect);
        r.add(effects::kAnalogFilterControlEffect);
        r.add(effects::kPlateReverbEffect);
        r.add(effects::kStereoImagerEffect);
        r.add(effects::kFreqShifterEffect);
        r.add(effects::kResonatorEffect);
        r.add(effects::kReverseReverbEffect);
        r.add(effects::kTranceGateEffect);
        r.add(effects::kDynamicEqEffect);
        return r;
    }();
    return registry;
}
} // namespace fx
