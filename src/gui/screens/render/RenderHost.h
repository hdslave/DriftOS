// What RENDER AUDIO needs of the offline render (v1 ui/screens/render/RenderHost.h; REN-001…005): run a batch (one
// file per target) the domain builds from a RenderRequest and the render.* preferences, report the batch's progress
// and result, cancel it. The app hands it over in the "render" view (RenderView); without one RENDER reports that
// rendering is not available. Message thread only; status() is read every frame and never allocates.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens
{
// One batch (REN-001): MIX first, then the tracks in number order; one job each.
struct RenderRequest
{
    bool mix = false;         // OUT1-2 MASTER: the pattern (or the song) with the send / master FX
    bool arrangement = false; // RENDER MODE: the song instead of the current pattern, for every target
    std::uint32_t tracks = 0; // bit t-1: track t through its insert FX on a direct output
    int repeats = 1;          // 1, 2, 4, 8 (PATTERN; the song plays once)
    int destination = 0;      // 0 LIBRARY, 1 EXTERNAL, 2 TO TRACK (one empty track without steps per file, undoable)
    int scene = 0, pattern = 0; // 0-based, the current ones
    std::uint8_t directOutputs = 0; // bits 0…2: OUT 3–4, 5–6, 7–8
};

struct RenderStatus
{
    bool busy = false;          // rendering, writing, and then the open project's recovery copy
    bool loading = false;       // the running job waits for samples of its scenes that are still being loaded
    int index = 0, count = 0;   // the running job (0-based) of the batch
    float fraction = 0;         // of the whole batch, 0–1
    int written = 0;            // files finished in the last batch
    bool cancelled = false;     // the last batch was cancelled
    bool failed = false;        // the last batch stopped on an error (error says why)
    std::uint32_t finished = 0; // +1 when a batch ends (any way)
    std::string error, lastFile;
    std::vector<std::string> missing; // samples and plug-ins the last batch's files are without, and where
    double peakDb = -120;       // REN-020 analysis: the highest peak in the files (after NORMALIZE)
    double clippedDb = 0;       // how far an integer file's signal went over 0 dBFS and was cut off (0 = not)
    double bars = 0, bpm = 0;   // REN-021: the last file's length in bars and its tempo
};

class RenderHost
{
public:
    virtual ~RenderHost() = default;
    // false = refused at once (busy, no project, EXTERNAL without a USB stick); status().error says why.
    virtual bool start(const RenderRequest&) = 0;
    virtual void cancel() = 0;
    virtual const RenderStatus& status() const = 0;
    // The tracks of a scene (0-based) TO TRACK may use: SAMPLE tracks without a sample that no step plays.
    virtual int freeTracks(int scene) const = 0;
    // The tracks with something on them in any scene of the song (bit t-1: track t): what ARRANGEMENT can render.
    virtual std::uint16_t songTracks() const = 0;
    // Where the files go, for the summary ("Library / RenderedAudio").
    virtual std::string_view destinationName(bool external) const = 0;
    // EXTERNAL's places (the USB sticks), by name; empty: none, `why` says why. The screen asks which one when there are
    // several (chooseUsbTarget, by index), and start() writes to the one chosen.
    virtual std::vector<std::string> usbTargets(std::string& why) = 0;
    virtual void chooseUsbTarget(int index) = 0;
};

// The "render" view (null host = rendering not available).
struct RenderView
{
    RenderHost* host = nullptr;
};
} // namespace gui::screens
