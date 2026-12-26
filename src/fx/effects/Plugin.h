// PLUGIN (freesp16 PR #16's "plugin" effect; plan §10.2): an FX slot that runs a hosted CLAP effect. The slot's shell
// and processor wrap it like any other type (type changes fade, FX mode, idle, the knob's step locks and LFO); what it
// runs is a HostedEffect the engine hands it per scene and slot (engine/fx/FxPlugin.h: plugin/adapters/PluginEffect,
// installed by the plug-in host through the bridge). The hosted effect mixes and bypasses against its own
// latency-aligned dry path, so the shell's mix law is WetOnly and the two controls are passed on:
//   k5       MIX, 0–100 % (default 100 %): dry 1 − v, wet v (v1's CrossfadeK5 law)
//   kBypass  the slot's BYPASS (engine/fx/FxModel puts it here instead of the processor's own bypass, whose dry copy
//            would not be delayed by the plug-in's latency)
//   kSend    the slot is the Send FX (FxModel)
// The second STOP (kClearState) silences the hosted effect as it clears a built-in one.
// Without a hosted effect (none chosen, not installed, the scan still running) an insert or MASTER slot passes its
// input, a SEND slot returns silence. Registered as "plugin", every slot kind; the model's EffectType::Plugin.
#pragma once

#include "base/PluginClips.h"
#include "base/TrackFeed.h"

#include "fx/EffectBase.h"
#include "fx/effects/Effects.h"

namespace fx
{
// What a PLUGIN slot runs. Audio thread, except as noted; never allocates or locks.
class HostedEffect
{
public:
    // Exactly 64 frames, in place: what the slot hears (MIX and BYPASS applied, latency compensated).
    virtual void process(const ProcessContext& ctx, float* left, float* right) noexcept = 0;
    virtual void setMix(float wet01) noexcept = 0; // any thread
    virtual void setBypass(bool on) noexcept = 0;  // any thread
    virtual int latencySamples() const noexcept = 0;
    // Its tail in frames, as the plug-in reports it after process() (CLAP tail extension); -1 = not reported,
    // EffectBase::kNeverQuiet = infinite. Audio thread.
    virtual int tailFrames() const noexcept { return -1; }
    // The slot runs it no more (another scene's took its place, it was uninstalled): a plug-in that is processing
    // stops processing in this call, on the audio thread. Run again later, it starts again.
    virtual void drop(const ProcessContext& ctx) noexcept = 0;
    // The second STOP (FX-036), once the slot has faded out: what still sounds in it ends here. It runs on, and what
    // the slot hears from here on sounds as before. Audio thread.
    virtual void silence() noexcept {}
    // The code it runs in, as engine::sources::InstrumentSource::library(): one key per loaded plug-in binary; null =
    // not known (every null key counts as one binary). Any thread.
    virtual void syncClips(const base::ClipBlock&, int) noexcept {}
    virtual const void* library() const noexcept { return nullptr; }
    // The tracks it may listen to and the one it is on. Audio thread, when a slot takes it and after a track exchange.
    virtual void setTracks(const base::TrackInputs&) noexcept {}
    // A track it listens to sounds: its slot does not sleep, or wakes. It asks for its tracks in this call too, so one
    // that nothing runs hears them start. Audio thread.
    virtual bool hearsTracks() noexcept { return false; }

protected:
    ~HostedEffect() = default; // owned above fx (refcounted by the plug-in host and the bridge)
};

namespace effects
{
class Plugin final : public EffectBase
{
public:
    enum Option : int
    {
        kBypass = 0,
        kSend = 1
    };
    static constexpr int kMix = 5; // the knob (internal index k)

    // FX sleep waits this long after a hosted effect that reports no tail goes quiet: the longest built-in delay.
    static constexpr double kUnknownTailMs = 4000.0;

    void prepare(double sampleRate, int) override { fs_ = sampleRate; }
    void reset() noexcept override {}
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    int latencySamples() const noexcept override { return node_ != nullptr ? node_->latencySamples() : 0; }
    int quietWindowFrames() const noexcept override;
    bool needsSilentInput(const ProcessContext&) const noexcept override
    {
        return node_ != nullptr && node_->hearsTracks();
    }

    // The slot's hosted effect (FxSlotBank; null = none), given the slot's MIX and BYPASS. The one it replaces is not
    // called again here (the bank drops it).
    void setNode(HostedEffect* node) noexcept;
    HostedEffect* node() const noexcept { return node_; }
    float mix() const noexcept { return mix_; }
    bool bypassed() const noexcept { return bypass_; }
    bool send() const noexcept { return send_; }

private:
    HostedEffect* node_ = nullptr;
    double fs_ = 44100.0;
    float mix_ = 1.0f;
    bool bypass_ = false, send_ = false;
};
} // namespace effects

inline bool isPluginEffect(const EffectDescriptor& d) noexcept // the descriptor of effects::Plugin
{
    return d.create == effects::kPluginEffect.create;
}
} // namespace fx
