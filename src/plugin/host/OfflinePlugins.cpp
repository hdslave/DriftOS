#include "plugin/host/OfflinePlugins.h"

#include "plugin/clap/Presets.h"

#include "base/Log.h"
#include "engine/bridge/EngineBridge.h"
#include <algorithm>

namespace plugin::host
{
namespace
{
// Only the offline freeze job uses this instrument. Copy its output before any
// insert, send, fader, crossfader or master processing.
class PrintingInstrument final : public adapters::PluginInstrument
{
public:
    PrintingInstrument(std::unique_ptr<clap::Instance> instance, PrintCapture& capture)
        : PluginInstrument(std::move(instance)), capture_(capture)
    {
    }
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        using engine::notes::NoteKind;
        const int at = capture_.blockStart + e.frame;
        if (e.kind == NoteKind::Choke && capture_.isolate < 0 &&
            capture_.chokeCount < static_cast<int>(capture_.chokes.size()))
            capture_.chokes[capture_.chokeCount++] = at;
        if (e.kind == NoteKind::On)
        {
            if (capture_.isolate < 0)
            {
                if (capture_.count < static_cast<int>(capture_.onsets.size()))
                    capture_.onsets[capture_.count++] = at;
            }
            else if (at == capture_.isolate)
                capture_.held = e.noteId;
            else
                return;
        }
        if (capture_.isolate >= 0)
        {
            if (e.kind == NoteKind::Choke || e.kind == NoteKind::AllOff)
                return; // these are applied live to the individual recordings
            if (e.kind == NoteKind::Off)
            {
                if (! capture_.held || e.noteId != capture_.held)
                    return;
                capture_.off = at;
                capture_.held = 0;
            }
        }
        PluginInstrument::push(e);
    }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        if (! PluginInstrument::render(ctx, l, r))
            return false;
        std::copy_n(l, ctx.frames, capture_.audio.l);
        std::copy_n(r, ctx.frames, capture_.audio.r);
        return true;
    }

private:
    PrintCapture& capture_;
};
constexpr const char* kTag = "clap-render";
} // namespace

OfflinePlugins::OfflinePlugins(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                               clap::HostInfo info)
    : registry_(registry), bridge_(bridge), sampleRate_(sampleRate), info_(std::move(info))
{
}

OfflinePlugins::~OfflinePlugins()
{
    for (auto* n : instruments_)
        n->release();
    for (auto* n : effects_)
        n->release();
}

base::Result<std::unique_ptr<clap::Instance>> OfflinePlugins::make(const std::string& path, const std::string& pluginId,
                                                                   clap::Role role, std::span<const std::byte> state,
                                                                   const std::string& presetRef, bool strictState)
{
    auto made = clap::Instance::create(registry_, path, pluginId, role, info_);
    if (! made)
        return made.error();
    auto& inst = *made.value();
    std::uint32_t kind = 0;
    std::string location, key;
    if (! state.empty())
    {
        if (auto r = inst.loadState(state); ! r)
        {
            if (strictState)
                return r.error();
            APP_LOG_WARN(kTag, "%s: state not restored: %s", pluginId.c_str(), r.error().message.c_str());
        }
    }
    else if (! presetRef.empty() && clap::parsePresetRef(presetRef, kind, location, key))
    {
        // No state (a plug-in that cannot save one): the preset it came from, as PluginTracks::bringUp loads it.
        if (auto r = inst.loadPreset(kind, location, key); ! r)
        {
            if (strictState)
                return r.error();
            APP_LOG_WARN(kTag, "%s: preset %s not loaded: %s", pluginId.c_str(), presetRef.c_str(),
                         r.error().message.c_str());
        }
    }
    // Before activate (CLAP lets it be set at any time on the main thread; a plug-in may size its work by it).
    if (inst.setOfflineRender(true))
        ++offline_;
    if (auto r = inst.activate(sampleRate_); ! r)
        return r.error();
    inst.clearDirty();
    return made;
}

base::Result<void> OfflinePlugins::addInstrument(int scene, int track, const std::string& path,
                                                 const std::string& pluginId, std::span<const std::byte> state,
                                                 bool bypass, const std::string& presetRef, PrintCapture* capture)
{
    auto made = make(path, pluginId, clap::Role::Instrument, state, presetRef, capture != nullptr);
    if (! made)
        return made.error();
    adapters::PluginInstrument* node = capture ? new PrintingInstrument(std::move(made.value()), *capture)
                                               : new adapters::PluginInstrument(std::move(made.value()));
    node->setBypass(bypass); // before the install: the engine never renders it un-bypassed
    if (! node->installInto(bridge_, scene, track))
    {
        node->release();
        return base::Result<void>::failure("The engine is busy", pluginId);
    }
    instruments_.push_back(node);
    return {};
}

base::Result<void> OfflinePlugins::addEffect(int scene, int slot, const std::string& path, const std::string& pluginId,
                                             std::span<const std::byte> state, const std::string& presetRef)
{
    auto made = make(path, pluginId, clap::Role::Effect, state, presetRef);
    if (! made)
        return made.error();
    auto* node = new adapters::PluginEffect(std::move(made.value()));
    if (! node->installInto(bridge_, scene, slot))
    {
        node->release();
        return base::Result<void>::failure("The engine is busy", pluginId);
    }
    effects_.push_back(node);
    return {};
}

void OfflinePlugins::idle(std::uint32_t nowMs)
{
    for (auto* n : instruments_)
    {
        n->instance().idle(nowMs);
        n->instance().attach(); // dropped from the engine's fades: playable again (a no-op otherwise, or mid-restart)
    }
    for (auto* n : effects_)
    {
        n->instance().idle(nowMs);
        n->refresh(); // a restart may have changed its latency
    }
}
} // namespace plugin::host
