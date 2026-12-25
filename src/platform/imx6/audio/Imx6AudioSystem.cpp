// The unit's audio devices (see Imx6AudioSystem.h).
#include "platform/imx6/audio/Imx6AudioSystem.h"

#include "deck/platforms/sp16/boards/Djs1000Board.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/shared/Settings.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/linux/audio/AlsaCards.h"
#include "platform/shared/linux/audio/AlsaPcmDevice.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace platform::imx6
{
namespace
{
namespace alsa = shared::linux_alsa;

std::string pcmSetting(const hal::PlatformSettings& s, const char* key, const char* fallback)
{
    auto v = shared::setting(s, key, fallback);
    return v == "none" || v == "0" ? std::string() : v;
}

// A linear gain setting: `fallback` when absent, else clamped to [0, max].
float gainSetting(const hal::PlatformSettings& s, const char* key, float fallback, float max)
{
    const auto v = shared::setting(s, key);
    char* end = nullptr;
    const double gain = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || *end != '\0' || ! std::isfinite(gain))
        return fallback;
    return static_cast<float>(std::clamp(gain, 0.0, static_cast<double>(max)));
}

float gainSetting(const hal::PlatformSettings& s, const char* key)
{
    return gainSetting(s, key, 0.5f, 1.0f);
}
} // namespace

Imx6AudioSystem::Imx6AudioSystem(const base::threads::ThreadMap& map, const hal::PlatformSettings& settings,
                                 DjsAudioState* djs)
    : map_(map), djs_(djs)
{
    namespace deckBoards = deck::platform::imx6::boards;
    const auto* phonesPcm = djs_ ? deckBoards::kDjsPhonesPcm : boards::kPhonesPcm;
    codec_.mainPcm = pcmSetting(settings, "main_pcm", djs_ ? deckBoards::kDjsMainPcm : boards::kMainPcm);
    codec_.phonesPcm = pcmSetting(settings, "phones_pcm", phonesPcm);
    codec_.lineInPcm = pcmSetting(settings, "line_in_pcm", phonesPcm);
    codec_.mainGain = gainSetting(settings, "main_gain");
    codec_.phonesGain = gainSetting(settings, "phones_gain");
    if (djs_)
        return; // the DJS-1000 has no TDM DAC or physical filter loop
    codec_.loopPcm = pcmSetting(settings, "filter_loop", boards::kLoopPcm);
    configure(settings);
    codec_.lockMemory = shared::settingBool(settings, "lock_memory", true);
    codec_.pcmTraceDirectory = shared::setting(settings, "audio_pcm_trace");
    // The analog loop's unity round-trip calibration (CodecOptions::sendGain / returnGain).
    codec_.sendGain = gainSetting(settings, "filter_send_gain", CodecOptions {}.sendGain, 1.0f);
    codec_.returnGain = gainSetting(settings, "filter_return_gain", CodecOptions {}.returnGain, 4.0f);
    if (const auto m = shared::setting(settings, "audio_map"); ! m.empty())
        mapNote_ = io::parseTdmMap(m, codec_.map) ? "audio_map " + m : "audio_map " + m + " IGNORED (bad syntax)";
    if (shared::settingBool(settings, "filter_board", true))
    {
        loop_ = std::make_unique<Imx6AnalogLoop>();
        codec_.loop = loop_.get();
    }
}

void Imx6AudioSystem::configure(const hal::PlatformSettings& settings)
{
    codec_.dither = shared::settingBool(settings, "dither", codec_.dither);
    codec_.diagnostics = shared::setting(settings, "audio_diagnostics") == "1";
    codec_.auxPlaybackHeadroom = shared::settingBool(settings, "audio_aux_headroom", codec_.auxPlaybackHeadroom);
    codec_.filterReturnHeadroom = shared::settingBool(settings, "audio_filter_return_headroom", codec_.filterReturnHeadroom);
    codec_.loopRest = shared::settingBool(settings, "audio_filter_loop_rest", codec_.loopRest);
}

hal::AudioDeviceInfo Imx6AudioSystem::internal() const
{
    hal::AudioDeviceInfo i;
    i.id = "default";
    i.name = "Internal (MAIN, OUT 3-8, PHONES, LINE IN, FILTER LOOP)";
    i.kind = hal::AudioDeviceKind::Internal;
    const bool phones = ! codec_.phonesPcm.empty(), lineIn = ! codec_.lineInPcm.empty(), loop = ! codec_.loopPcm.empty();
    if (djs_)
    {
        i.name = "Internal (MAIN, PHONES, LINE IN)";
        i.layouts = {{44100.0, lineIn ? 2 : 0, phones ? 4 : 2, {hal::SampleFormat::S24}}};
        return i;
    }
    i.layouts = {{44100.0, lineIn ? (loop ? 4 : 2) : 0, 2 * io::kTdmPairs + (phones ? (loop ? 4 : 2) : 0),
                  {hal::SampleFormat::S16, hal::SampleFormat::S24}}};
    return i;
}

std::vector<hal::AudioDeviceInfo> Imx6AudioSystem::list()
{
    std::vector<hal::AudioDeviceInfo> out {internal()};
    const auto cards = alsa::parseAlsaCards(alsa::readProcText("/proc/asound/cards"));
    for (const auto& c : cards)
    {
        if (! c.usbAudio())
            continue;
        hal::AudioDeviceInfo d;
        d.id = "alsa:hw:CARD=" + c.id + ",DEV=0";
        d.name = c.name;
        d.kind = hal::AudioDeviceKind::Usb;
        d.layouts = alsa::rateLayouts(
            alsa::parseUsbStream(alsa::readProcText("/proc/asound/card" + std::to_string(c.index) + "/stream0")),
            alsa::kCandidateRates);
        out.push_back(std::move(d));
    }
    for (auto& s : shared::softwareDevices())
        out.push_back(std::move(s));
    return out;
}

base::Result<std::unique_ptr<hal::AudioDevice>> Imx6AudioSystem::open(const hal::AudioRequest& request)
{
    using R = base::Result<std::unique_ptr<hal::AudioDevice>>;
    if (shared::isSoftwareDevice(request.id))
        return shared::openSoftwareDevice(request, map_);
    if (request.id == "default" || request.id == "int")
    {
        if (djs_)
            return openDeckDjsAudio(internal(), request,
                                    {codec_.mainPcm, codec_.phonesPcm, codec_.lineInPcm,
                                     codec_.mainGain, codec_.phonesGain, *djs_}, map_);
        auto d = CodecGroup::open(internal(), request, codec_, map_);
        if (! d)
            return d.error();
        return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
    }
    if (request.id.starts_with("alsa:"))
    {
        hal::AudioDeviceInfo info;
        info.id = request.id;
        info.name = request.id.substr(5);
        info.kind = hal::AudioDeviceKind::Usb;
        auto d = alsa::AlsaPcmDevice::open(info, request.id.substr(5), request, map_,
                                           request.secondary ? base::threads::Role::UsbAudio
                                                             : base::threads::Role::Audio);
        if (! d)
            return d.error();
        return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
    }
    return R::failure("Audio device not found", request.id);
}

std::string Imx6AudioSystem::describe() const
{
    return "audio " + codec_.mainPcm + (codec_.phonesPcm.empty() ? "" : " + " + codec_.phonesPcm) +
           (mapNote_.empty() ? "" : " (" + mapNote_ + ")") + (loop_ ? ", filter board on" : ", filter board off");
}
} // namespace platform::imx6
