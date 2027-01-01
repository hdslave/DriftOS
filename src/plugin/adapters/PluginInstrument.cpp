#include "plugin/adapters/PluginInstrument.h"

#include "engine/bridge/EngineBridge.h"

#include <algorithm>

namespace plugin::adapters
{
PluginInstrument::PluginInstrument(std::unique_ptr<clap::Instance> instance) noexcept : instance_(std::move(instance))
{
}

void PluginInstrument::release() const noexcept
{
    if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete this; // rt-ok: the last reference is dropped on the message thread (bridge collect, host)
}

void PluginInstrument::releaseFn(const void* p) noexcept
{
    if (p != nullptr)
        static_cast<const PluginInstrument*>(static_cast<const engine::sources::InstrumentSource*>(p))->release();
}

bool PluginInstrument::installInto(engine::bridge::EngineBridge& bridge, int scene, int track)
{
    retain();
    if (bridge.installRaw(engine::bridge::InstallKind::Instrument, scene, track,
                          static_cast<const engine::sources::InstrumentSource*>(this), &releaseFn))
        return true;
    // installRaw freed the message's object (our new reference) when the queue was full.
    return false;
}

void PluginInstrument::push(const engine::notes::NoteEvent& e) noexcept
{
    // BYPASS: no notes. A sustain pedal's lift still reaches it, or it would sustain on when BYPASS ends.
    const bool pedalLift = e.kind == engine::notes::NoteKind::Cc && e.key == 64 && e.value < 64.0f;
    if (! bypass_.load(std::memory_order_acquire) || pedalLift)
        instance_->pushNote(e);
}

bool PluginInstrument::render(const engine::BlockContext& ctx, float* l, float* r) noexcept
{
    return renderWithInput(ctx, {}, l, r);
}

bool PluginInstrument::renderWithInput(const engine::BlockContext& ctx, engine::sources::LineInput input, float* l,
                                       float* r) noexcept
{
    if (! bypass_.load(std::memory_order_acquire))
    {
        choked_ = false;
        // STOP cuts the instrument, including a held note or a long release. An ordinary pause
        // releases notes normally. FX slots receive their own silence request on the second STOP.
        if (ctx.cutInstrumentsThisBlock)
        {
            if (instance_->noteDialect() == clap::NoteDialect::None)
                instance_->resetNow();
            else
            {
                engine::notes::NoteEvent choke;
                choke.kind = engine::notes::NoteKind::Choke;
                instance_->pushNote(choke);
            }
        }
        else if (ctx.stoppedThisBlock)
            allNotesOff(0);
        return instance_->process(ctx, input.left, input.right, l, r, input.tracks);
    }
    if (! choked_)
    {
        engine::notes::NoteEvent choke; // every note, after this block's own (a note struck in it included)
        choke.kind = engine::notes::NoteKind::Choke;
        choke.frame = static_cast<std::uint8_t>(std::clamp(ctx.frames - 1, 0, engine::kBlockFrames - 1));
        instance_->pushNote(choke);
        choked_ = true;
    }
    instance_->process(ctx, nullptr, nullptr, unheardL_.data(), unheardR_.data()); // its edits, flushes: not heard
    return false;
}

void PluginInstrument::drop(const engine::BlockContext& ctx) noexcept
{
    if (! instance_->processingNow())
    {
        instance_->leaveTransport(); // asleep or never started: the host detaches it at once
        return;
    }
    if (! instance_->detach()) // Running -> DetachRequested
        instance_->process(ctx, nullptr, nullptr, unheardL_.data(), unheardR_.data()); // the block that lets go
}

void PluginInstrument::allNotesOff(int frame) noexcept
{
    if (bypass_.load(std::memory_order_acquire))
        return; // choked as BYPASS began
    engine::notes::NoteEvent e;
    e.kind = engine::notes::NoteKind::AllOff;
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : frame);
    instance_->pushNote(e);
}
} // namespace plugin::adapters
