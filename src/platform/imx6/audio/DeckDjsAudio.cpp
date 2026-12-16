#include "platform/imx6/audio/DeckDjsAudio.h"

#include "base/rt/RealtimeContract.h"
#include "deck/platforms/sp16/audio/CodecGroup.h"

namespace platform::imx6
{
namespace
{
class DjsDevice final : public hal::AudioDevice, private deck::hal::AudioCallback
{
public:
    explicit DjsDevice(hal::AudioDeviceInfo info) : info_(std::move(info)) {}

    base::Result<void> open(const hal::AudioRequest& request, const DjsAudioConfig& config,
                            const base::threads::ThreadMap& map)
    {
        const auto& spec = map[base::threads::Role::Audio];
        map_[deck::base::threads::Role::Audio] = {spec.realtime, spec.priority, spec.cores, spec.stackBytes};
        deck::platform::imx6::CodecOptions options;
        options.djs1000 = true;
        options.mainPcm = config.mainPcm;
        options.phonesPcm = config.phonesPcm;
        options.lineInPcm = config.lineInPcm;
        options.loopPcm.clear();
        options.mainGain = config.mainGain;
        options.phonesGain = config.phonesGain;
        options.phonesLevel = &config.state.phonesLevel;
        options.audioLive = &config.state.live;
        deck::hal::AudioDeviceInfo nativeInfo;
        nativeInfo.id = info_.id;
        nativeInfo.name = info_.name;
        nativeInfo.kind = deck::hal::AudioDeviceKind::Internal;
        const deck::hal::AudioRequest nativeRequest {request.id, request.rate, request.periodFrames, request.periods,
                                                      request.inputChannels, request.outputChannels, request.secondary};
        auto opened = deck::platform::imx6::CodecGroup::open(std::move(nativeInfo), nativeRequest, options, map_);
        if (! opened)
            return base::Result<void>::failure(opened.error().message, opened.error().detail);
        device_ = std::move(opened.value());
        const auto& f = device_->format();
        format_ = {f.rate, f.periodFrames, f.periods, f.inputChannels, f.outputChannels, hal::SampleFormat::S24};
        for (const auto& input : device_->inputs())
            inputs_.push_back({input.name});
        for (const auto& output : device_->outputs())
            outputs_.push_back({output.name});
        return {};
    }

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputs_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputs_; }

    base::Result<void> start(hal::AudioCallback& callback) override
    {
        if (callback_ != nullptr)
            return {};
        callback_ = &callback;
        const auto result = device_->start(*this);
        if (! result)
        {
            callback_ = nullptr;
            return base::Result<void>::failure(result.error().message, result.error().detail);
        }
        return {};
    }

    void stop() override
    {
        device_->stop();
        callback_ = nullptr;
    }

    bool lost() const noexcept override { return device_->lost(); }
    float takeLoad() noexcept override { return device_->takeLoad(); }
    hal::AudioStats stats() const noexcept override
    {
        const auto s = device_->stats();
        return {s.periods, s.xruns, s.outputLatencyFrames, s.inputLatencyFrames, s.load};
    }

private:
    void prepare(const deck::hal::AudioFormat&) override { callback_->prepare(format_); }

    void process(const deck::hal::AudioIO& io) noexcept override
    {
        const base::rt::ScopedRealtimeThread rt;
        callback_->process({io.inputs, io.outputs, io.frames, io.periodIndex, io.wakeNs});
    }

    void stopped() noexcept override { callback_->stopped(); }

    deck::base::threads::ThreadMap map_;
    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputs_, outputs_;
    hal::AudioCallback* callback_ = nullptr;
    std::unique_ptr<deck::platform::imx6::CodecGroup> device_; // stops and joins before the callback state is released
};
} // namespace

base::Result<std::unique_ptr<hal::AudioDevice>> openDeckDjsAudio(hal::AudioDeviceInfo info,
                                                               const hal::AudioRequest& request,
                                                               const DjsAudioConfig& config,
                                                               const base::threads::ThreadMap& map)
{
    auto device = std::make_unique<DjsDevice>(std::move(info));
    if (auto r = device->open(request, config, map); ! r)
        return r.error();
    return std::unique_ptr<hal::AudioDevice>(std::move(device));
}
} // namespace platform::imx6
