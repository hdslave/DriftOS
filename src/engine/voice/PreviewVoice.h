// The BROWSE preview voice (LIB-011): plays each SampleBuffer it is given once, from its first frame, added into
// BlockContext's aux pair (BlockBuffers::aux, post-master). Every install() is a new audition: it fades the current
// preview out over 2 ms and starts the buffer, even one with the address of the buffer it played last (a pool-resident
// file selected again, or a new decode placed where the last, freed, preview was: the address is no identity). The
// bridge calls it once per request (EngineBridge::installPreview); install(nullptr) fades out and stops. Gain changes
// ramp over one block. Real-time: noexcept, no allocation.
#pragma once

#include "engine/Block.h"
#include "engine/voice/VoiceHead.h"

namespace engine::voice
{
class PreviewVoice
{
public:
    PreviewVoice() = default;
    ~PreviewVoice();
    PreviewVoice(const PreviewVoice&) = delete;
    PreviewVoice& operator= (const PreviewVoice&) = delete;

    void prepare(double sampleRate); // message thread

    // ---- audio thread, block start ----
    void install(const SampleBuffer*) noexcept;
    void stop() noexcept { fadeHead(head_, fadeFrames_); }
    void setGain(float) noexcept; // linear, ramped over the next block
    float gain() const noexcept { return target_; } // the gain setGain last asked for
    void render(float* auxL, float* auxR) noexcept; // adds 64 frames
    bool active() const noexcept { return head_.active || fading_.active; }

private:
    double engineRate_ = 44100.0;
    int fadeFrames_ = 88;
    Head head_, fading_;
    float gain_ = 1.0f, target_ = 1.0f;
    alignas(16) float scratch_[2][kBlockFrames] {};
    alignas(16) float seam_[2][kBlockFrames] {};
};
} // namespace engine::voice
