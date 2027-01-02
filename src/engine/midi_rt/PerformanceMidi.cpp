#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"

#include <bit>

namespace engine::midi_rt
{
void MidiStage::setXyMidi(int index, int value) noexcept
{
    if (index >= 0 && index < 5)
        xyMidi_.map[static_cast<unsigned>(index)] =
            index == 0 ? std::clamp(value, 0, base::kMidiChannels) : index == 4 ? std::clamp(value, 0, 3) : std::clamp(value, -1, 119);
}

void MidiStage::performanceOut(const BlockContext& ctx, std::uint32_t ports) noexcept
{
    if (!xyMidi_.map[0] && !xyMidi_.held && !trackPad_.track && !padMidi_.held)
        return;
    if (loadingPrograms_ || !out_[static_cast<unsigned>(Enable::NoteCc)])
        ports = 0;
    const auto sender = [this](const XyMidi& source) {
        return [this, &source](std::uint32_t mask, int channel, int cc, int value) {
            if (value || cc != source.sent[3])
                return sendCc(mask, channel, cc, value, blockStart_);
            for (; mask; mask &= mask - 1)
            {
                const int port = std::countr_zero(mask);
                outSched_.releaseTouch(port, channel, cc);
                ccCache_[static_cast<std::size_t>(port)][static_cast<std::size_t>(channel)][static_cast<std::size_t>(cc)] = 0;
            }
        };
    };
    const int interval = static_cast<int>(ctx.sampleRate / 100.0);
    if (xyMidi_.map[0] || xyMidi_.held)
    {
        const auto& xy = engine_->xyFx();
        xyMidi_.process(ports, xy.held() || xy.engaged(), xy.x(), xy.y(), ctx.frames, interval, sender(xyMidi_));
    }
    if (!trackPad_.track && !padMidi_.held)
        return;
    const int track = trackPad_.track - 1;
    const int scene = engine_->router().scene();
    const bool valid = track >= 0 && track < base::kTracks && scene == trackPad_.scene &&
                       model::isExternalMidi(engine_->router().settings(scene, track).type);
    trackPad_.process(padMidi_, ports, valid ? outChannel(track) : 0, ctx.frames, interval, sender(padMidi_));
}
} // namespace engine::midi_rt
