// The built-in effects' descriptors (one per effect, defined in its own file; the catalogue order is
// fx/EffectRegistry.cpp's). No static registration: the registry lists these explicitly.
#pragma once

#include "fx/EffectDescriptor.h"

namespace fx::effects
{
extern const EffectDescriptor kAnalogFilterControlEffect;
extern const EffectDescriptor kChorusEffect;
extern const EffectDescriptor kCompressorEffect;
extern const EffectDescriptor kDistortionEffect;
extern const EffectDescriptor kDuckerEffect;
extern const EffectDescriptor kFlangerEffect;
extern const EffectDescriptor kGainTestEffect;
extern const EffectDescriptor kInsertDelayEffect;
extern const EffectDescriptor kLoFiEffect;
extern const EffectDescriptor kMultiModeFilterEffect;
extern const EffectDescriptor kNoneEffect;
extern const EffectDescriptor kParametricEqEffect;
extern const EffectDescriptor kPhaserEffect;
extern const EffectDescriptor kPingPongEffect;
extern const EffectDescriptor kPluginEffect;
extern const EffectDescriptor kReverbEffect;
extern const EffectDescriptor kReverseReverbEffect;
extern const EffectDescriptor kTranceGateEffect;
extern const EffectDescriptor kDynamicEqEffect;
extern const EffectDescriptor kSendDelayEffect;
extern const EffectDescriptor kVintagePitchEffect;
// tristantinus's SP-16 APP (its own designs, ported with the author's permission): the track inserts only
extern const EffectDescriptor kRingModEffect;
extern const EffectDescriptor kTremoloEffect;
extern const EffectDescriptor kAutoPanEffect;
extern const EffectDescriptor kAutoWahEffect;
extern const EffectDescriptor kLimiterEffect;
extern const EffectDescriptor kChannelEqEffect;
extern const EffectDescriptor kParamEqEffect;
extern const EffectDescriptor kTransientEffect;
extern const EffectDescriptor kTapeEchoEffect;
extern const EffectDescriptor kStereoImagerEffect;
extern const EffectDescriptor kFreqShifterEffect;
extern const EffectDescriptor kResonatorEffect;
extern const EffectDescriptor kPlateReverbEffect; // every FX slot
} // namespace fx::effects
