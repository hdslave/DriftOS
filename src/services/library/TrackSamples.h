// The library's API for the domain layer: which sample each (scene, track) plays (LIB-012/013/030/031; ported from
// v1 services/library/TrackLoader + TrackSampleSync, without the engine: services may not include engine/).
//
//   load(scene, track, modelPath, R, done)    the file a SampleRef::path names ("$Lib/…", "$Bundle/…", "$Ext:<n>/…",
//                                              absolute; Locations.h) decoded for engine rate R on a worker
//   loadFile(scene, track, file, R, done)     a BROWSE load: the file is also hashed (LoadInfo::contentId) so the
//                                              caller can add refFor(file, info) to the project's pool
//   sync(project, scene, track, R) / syncAll  the model's choice: tracks[t].playback.sample → project.sample(id)->path;
//                                              a loadFile in flight is left to land while the model still names
//                                              what the slot held or loaded when it started (its done makes the
//                                              model edit: a BROWSE load, a finished take)
//   done(scene, track, Result<SampleHandle>, LoadInfo)   on the message thread (Workers::pump), once per load that is
//                                              not superseded: a retained buffer, or an error text
//   progress(scene, track)                     0…1 of the load in flight (1 when idle)
//   onInstalled(scene, track, buffer)          the slot's buffer or tempo changed (nullptr = cleared): the composition root
//                                              wires it to engine::bridge::EngineBridge::installSample (which takes
//                                              the engine's own reference)
//   pool().residentBytes() / limitBytes()      the memory meter;  pool().collect() once per frame frees what nobody
//                                              references beyond the cache budget
//
// A new load on a slot supersedes the one in flight there (it is cancelled; its done is not called). The old buffer
// keeps playing until the new one is installed (the transport never stops, UI-410). A load that fails clears the
// slot and reports the error; cancel() keeps the slot as it was. References: each slot holds one (the document's use)
// while it has a buffer. Reloads (SamplePool::reloadIfChanged) move every slot holding the old buffer to the new one
// when `pool().onReplaced` is wired to replace().
//
// Message thread only.
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "model/Project.h"
#include "services/library/Locations.h"
#include "services/library/SamplePool.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace services::library
{
// Where a save has put samples: (sample id, its model path before) → the model path of the copy. Two samples can have one
// path: the file was recorded over, or another stick has a file of that name.
using SavedPaths = std::map<std::pair<std::string, std::string>, std::string>;

// The content id in a sample's id, without the number of a copy (TrackSamples::refFor). "": the id says nothing about it.
std::string contentOf(std::string_view sampleId);

class TrackSamples
{
public:
    using Done = std::function<void(base::SceneIndex, base::TrackIndex, base::Result<SampleHandle>, const LoadInfo&)>;

    explicit TrackSamples(SamplePool& pool, SampleRoots roots = {});
    ~TrackSamples(); // gives back the slots' references (the engine keeps its own)
    TrackSamples(const TrackSamples&) = delete;
    TrackSamples& operator= (const TrackSamples&) = delete;

    void setRoots(SampleRoots roots) { roots_ = std::move(roots); }
    const SampleRoots& roots() const noexcept { return roots_; }
    SamplePool& pool() noexcept { return pool_; }

    void load(base::SceneIndex, base::TrackIndex, std::string_view modelPath, double engineRate, Done done = {});
    void loadFile(base::SceneIndex, base::TrackIndex, const std::filesystem::path& file, double engineRate,
                  Done done = {});
    // Loads (or clears) the slot to what the model names; a slot holding or loading the same alias, resolved
    // file and rate is left alone. An unknown sample id or unresolvable path reports kNotFound.
    void sync(const model::Project&, base::SceneIndex, base::TrackIndex, double engineRate, Done done = {});
    void syncAll(const model::Project&, double engineRate, Done done = {});
    // Syncs again every slot whose last load failed (new roots: a volume came back) or found another recording, when
    // there is another file now; the number tried.
    int retryFailed(const model::Project&, double engineRate, Done done = {});
    // A bundle save completed. Retry failed reads, including reads that report failure after the save.
    void retryBundleLoads(const model::Project&, double engineRate);

    // Tracks `a` and `b` of the scene exchange lanes (TRACK SETTING's swap): each slot, with its buffer and any load in
    // flight, now answers for the other track; that load lands there. Nothing is installed (the engine moved its own
    // references).
    void exchange(base::SceneIndex, base::TrackIndex a, base::TrackIndex b) noexcept;
    void cancel(base::SceneIndex, base::TrackIndex);
    void clear(base::SceneIndex, base::TrackIndex);
    void clearAll();
    // A verified move of the same audio and tempo file. Keep installed voices and buffers in place.
    void moved(const std::filesystem::path& source, const std::filesystem::path& target);
    // A save has written the project with its samples: those of `paths` are there now, and $Bundle is the bundle of
    // `roots`. The slots keep what they hold, which is the same audio.
    void saved(SampleRoots roots, const model::Project&, const SavedPaths& paths);
    // Moves every slot holding `oldBuffer` to `newBuffer` (wire SamplePool::onReplaced here).
    void replace(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer);

    const dsp::SampleBuffer* current(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return slot(s, t).buffer.get();
    }
    SidecarTempo tempo(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).tempo; }
    bool loading(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).request != 0; }
    float progress(base::SceneIndex, base::TrackIndex) const;
    // The model path the slot loads, else the one it holds or failed on ("" = none); the last error text ("" = none).
    const std::string& path(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return loading(s, t) ? slot(s, t).pending : slot(s, t).path;
    }
    const std::string& error(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).error; }
    // The slot holds another recording than the project's, by its name (onDifferent).
    bool different(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).different; }
    // The buffer is this sample's, as far as its id can tell: not that of another one with the same path.
    bool holds(base::SceneIndex s, base::TrackIndex t, std::string_view sampleId) const
    {
        const auto wanted = contentOf(sampleId);
        return wanted.empty() || slot(s, t).content.empty() || slot(s, t).content == wanted;
    }

    // The file behind the buffer current() returns ({} = none): where the model path led when it was loaded.
    std::filesystem::path file(base::SceneIndex s, base::TrackIndex t) const
    {
        return current(s, t) != nullptr ? slot(s, t).file : std::filesystem::path {};
    }
    // The pool entry for a file just loaded with loadFile: id = LoadInfo::contentId, path = its alias under the roots
    // (absolute outside them), name = the file name without extension.
    // Identical audio can have different stock tempo files. Keep the two paths distinct in the project. A file that a save
    // has copied into the project (placeBefore) is the project's sample still.
    model::SampleRef refFor(const std::filesystem::path& file, const LoadInfo& info,
                            const model::Project* project = nullptr) const;

    std::function<void(base::SceneIndex, base::TrackIndex, const dsp::SampleBuffer*)> onInstalled;
    // True: compare the sample's file with the content id that the project has of it. It costs a read of the file. One
    // that differs is loaded all the same (the player may have changed it) and named to onDifferent.
    std::function<bool(const model::SampleRef&)> verify;
    std::function<void(const std::string& name)> onDifferent;
    // Where a sample of the open project was before a save put it into the project's folder (edit::CommandBus::adoptedFrom).
    std::function<const std::string*(const model::SampleRef&)> placeBefore;

private:
    struct Slot
    {
        std::string path;    // model path of `buffer` (or of the failed load when `error` is set)
        std::filesystem::path file; // resolved under the roots at the time of the load
        double rate = 0;     // engine rate of `buffer`
        SampleHandle buffer; // the document's reference
        std::string content; // its content id: the file's for a loadFile, else the project's own; "" = not known
        SidecarTempo tempo;  // belongs to the installed file, even while another load is pending
        std::string pending; // model path of the load in flight
        std::string pendingContent;
        std::string replaces; // a loadFile in flight: the model path the slot held or loaded when it started
        bool different = false; // `buffer` is of another file than the project's (verify)
        bool fileLoad = false; // the load in flight is a loadFile's (decoded before the model names its file)
        std::filesystem::path pendingFile;
        double pendingRate = 0;
        SamplePool::RequestId request = 0;
        std::uint64_t generation = 0;
        std::string error;
    };
    bool replaced(const Slot&) const;
    static constexpr int kSlots = base::kScenes * base::kTracks;
    static int index(base::SceneIndex s, base::TrackIndex t) noexcept
    {
        return (s.valid() ? s.value() : 0) * base::kTracks + (t.valid() ? t.value() : 0);
    }
    Slot& slot(base::SceneIndex s, base::TrackIndex t) noexcept
    {
        return slots_[slotOf_[static_cast<std::size_t>(index(s, t))]];
    }
    const Slot& slot(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return slots_[slotOf_[static_cast<std::size_t>(index(s, t))]];
    }
    // A loadFile in flight decodes before its caller names the file in the model (in its done). A sync to what the
    // model named when it started leaves it to land; any other choice of the model supersedes it.
    static bool keepsFileLoad(const Slot& sl, const std::string& wanted) noexcept
    {
        return sl.request != 0 && sl.fileLoad && wanted == sl.replaces;
    }
    // `content`: the project's content id of the sample. `compare`: the file must have it (verify).
    void start(base::SceneIndex, base::TrackIndex, std::string modelPath, std::filesystem::path file,
               double engineRate, bool needContentId, Done done, std::string content = {}, bool compare = false);
    void fail(base::SceneIndex, base::TrackIndex, const base::Error&, const LoadInfo&, const Done&);
    void install(base::SceneIndex, base::TrackIndex, SampleHandle);

    SamplePool& pool_;
    SampleRoots roots_;
    std::uint64_t bundleEpoch_ = 0;
    std::array<Slot, kSlots> slots_ {};
    // (scene, track) → its slot and back: a load in flight names its slot, which exchange() may move to another lane.
    std::array<std::size_t, kSlots> slotOf_ {}, laneOf_ {};
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
