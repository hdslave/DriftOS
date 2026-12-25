// The unit's internal audio device (plan §13.1 "CodecGroup", replaces v1's juce-alsa AudioOut and the codec half of
// AlsaOutput): the AK4458 TDM16 PCM is the master and paces the period thread with ALSA waits; the AK4452,0
// PHONES playback (S24_LE, never linked to the master) and LINE IN capture (S24_LE, never linked: a
// linked capture's overrun stops the whole group, seen on a unit) run beside it non-blocking, one 44.1 kHz domain.
// The capture is kept one period behind, never more than two (snd_pcm_forward).
//
// The analog filter's insert loop is the AK4452,1 pair: FILTER SEND playback and FILTER RETURN capture, both
// non-blocking and unlinked like PHONES and LINE IN (v1: the loop PCM takes its clocks from the AK4452,0 streams).
//
// Logical channels (CodecMap.h): outputs MAIN L/R, OUT 3…8, PHONES L/R, FILTER SEND L/R; inputs LINE IN L/R, FILTER
// RETURN L/R. A request for fewer channels (AudioRequest: −1 = all, 0 = none) leaves the later streams closed. Fixed
// −6 dB on the DAC pairs and PHONES by default (F111), main_gain / phones_gain override. The analog loop is calibrated
// to unity round-trip gain (Prophet-6 --dsi-probe v2): the FILTER SEND is packed at sendGain (default 0.5, −6.02 dB:
// headroom for the DRIVE stage into the filter board) and the FILTER RETURN is scaled by returnGain after unpacking
// (default 2.1672 = 2.0 × 1.0836: undoes the send scaling plus the −0.697 dB passband insertion loss of the analog
// path at DAC=4); filter_send_gain / filter_return_gain override. The return's 180° inversion is the engine's
// (AudioTopology::invertAnalogReturn). The filter board's controls are analogLoop() (AnalogLoop.h).
#pragma once

#include "base/rt/FaultTally.h"
#include "base/rt/TimingHistogram.h"

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/CodecTrace.h"
#include "platform/imx6/io/LoopRest.h"
#include "platform/shared/audio/PlanarBuffers.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace platform::imx6
{
class Imx6AnalogLoop;

struct CodecOptions
{
    std::string mainPcm = boards::kMainPcm;
    std::string phonesPcm = boards::kPhonesPcm; // "" = no PHONES stream
    std::string lineInPcm = boards::kPhonesPcm; // "" = no LINE IN capture
    std::string loopPcm = boards::kLoopPcm;     // "" = no FILTER SEND / RETURN streams
    boards::TdmMap map = boards::kTdmMap;
    bool lockMemory = true;
    bool diagnostics = false;
    std::string pcmTraceDirectory; // optional USB folder, written after stop
    bool auxPlaybackHeadroom = true;
    bool filterReturnHeadroom = true;
    bool loopRest = false; // no transfers on the filter loop while nothing uses it (io/LoopRest.h)
    bool dither = false;
    float mainGain = 0.5f, phonesGain = 0.5f;
    float sendGain = 0.5f;      // FILTER SEND pack gain (−6.02 dB)
    float returnGain = 2.1672f; // FILTER RETURN gain: 2.0 (undoes sendGain) × 1.0836 (undoes the −0.697 dB analog loss)
    Imx6AnalogLoop* loop = nullptr; // the filter board's controls (may be null)
};

class CodecGroup final : public hal::AudioDevice
{
public:
    static base::Result<std::unique_ptr<CodecGroup>> open(hal::AudioDeviceInfo info, const hal::AudioRequest& request,
                                                          const CodecOptions& options,
                                                          const base::threads::ThreadMap& map);
    ~CodecGroup() override;

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    float takeLoad() noexcept override { return load_.take(); }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }
    hal::AnalogLoop* analogLoop() noexcept override;
    std::string describe() const;

    struct Pcm; // opaque: snd_pcm_t

private:
    CodecGroup(hal::AudioDeviceInfo info, const CodecOptions& options, const base::threads::ThreadMap& map);
    void run() noexcept;
    void closeStreams() noexcept;
    int openStreams() noexcept;
    int primePlayback(Pcm& pcm) noexcept;
    int primeStreams() noexcept;
    int startStreams() noexcept;
    int writeMain(bool early) noexcept;
    int writePeriod(bool starting, std::int64_t periodStart = 0, bool early = false) noexcept;
    void writeLoop(bool starting) noexcept;
    void beginLoopRest() noexcept;
    void endLoopRest() noexcept;
    bool recoverPeriod(int error) noexcept;
    bool writeAux(Pcm& pcm, const std::int32_t* bytes, bool starting) noexcept;
    void requestRepair(Pcm& pcm) noexcept;
    void repairLoop() noexcept;
    void wakeRepair() noexcept;
    enum GroupWork : std::uint32_t
    {
        Idle,
        Reopen,
        Close
    };
    int serviceGroup(GroupWork work) noexcept;
    void recordQueue() noexcept;
    void reportTiming() const noexcept;
    bool readCapture(Pcm& pcm, std::int32_t* bytes, int firstInput, float gain) noexcept;

    hal::AudioDeviceInfo info_;
    CodecOptions options_;
    const base::threads::ThreadMap& map_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputNames_, outputNames_;
    std::unique_ptr<Pcm> main_, phones_, lineIn_, send_, return_;
    std::vector<std::int16_t> tdm_;
    std::vector<std::int32_t> silence_, phonesBytes_, lineBytes_, sendBytes_, returnBytes_;
    shared::PlanarBuffers buffers_;
    io::PhonesOutput phonesOutput_;
    io::Dither dither_;
    std::array<float, 4> lastCap_ {};
    hal::AudioCallback* callback_ = nullptr;
    base::os::Thread thread_, repairThread_;
    std::atomic<std::uint32_t> repairEpoch_{0}, groupWork_{Idle};
    int groupResult_ = 0;
    bool sendHealthy_ = true, returnHealthy_ = true;
    io::LoopRest loopRest_;
    bool loopUsed_ = true; // this period's answer of the callback (with loopRest)
    std::uint64_t loopRests_ = 0, loopRestPeriods_ = 0;
    std::atomic<bool> quit_ {false}, lost_ {false};
    std::atomic<std::uint64_t> periods_ {0}, xruns_ {0};
    std::atomic<int> mainBufferFrames_ {0};
    // Only the device thread writes these; stop() reports them after joining it.
    std::uint64_t mainErrors_ = 0, recoveries_ = 0, recoveryAttempts_ = 0, auxOpenErrors_ = 0;
    int lastMainError_ = 0;
    std::int64_t lastRecoveryNs_ = 0;
    struct Diagnostics
    {
        base::rt::TimingHistogram capture, callback, packing, auxWrite, ready, queueProbe, mainWrite, wholePeriod;
        std::uint64_t queueSamples = 0, emptyQueue = 0, nearEmptyQueue = 0, queueErrors = 0;
        std::int64_t minQueued = 0;
        base::rt::FaultTally pageFaults; // the audio thread's, sampled once a period
    } timing_;
    std::unique_ptr<CodecTrace> trace_;
    hal::LoadMeter load_;
    std::string note_;
};
} // namespace platform::imx6
