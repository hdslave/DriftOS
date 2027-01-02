// Decodes the songs of the DECK tracks ahead of their playheads, on one background thread for all of them (role
// `stream`: real-time below the audio threads, so the interface cannot hold it up and it cannot hold up the audio).
//
// Each song (SongFeed) has its file and its window (dsp/SongWindow.h). Every pass gives each feed at most one chunk.
// A feed whose playhead is close to the window's end is served without a pause; one that is only filling its read-ahead
// rests after each piece. The thread sleeps while no song is loaded.
//
// A song's picture for the screen (dsp/SongPeaks.h) comes from the same thread: from what it decodes for the window, so
// the part around the playhead is there at once, and from a second reader that goes through the whole file once
// (SongListener). A short first pass for the beat grid may share the paced budget once all players have enough
// audio. The rest waits for a pass in which no window took anything. It finds the song's beats too
// (SongBeats.h). A song whose picture and beats are known from before (SongStore.h) is given them (restore) and is not
// read through again.
//
// All of it goes in short pieces of work with rests between them (services/store/Pace.h, which says why): about a
// twentieth of one core at the most. When the audio threads have much to do (setAudioLoad), the rests are longer, so
// that a song's analysis takes less than a hundredth; it takes longer, and the audio does not notice it. In the rests of
// the analysis the windows are looked at: finding the beats of a long song may take seconds that way, and a jump or a
// new song does not wait for it.
//
// add / remove / setAudioLoad: message thread. A feed lives as long as somebody holds it: the thread drops its reference
// on the next pass after remove.
#pragma once

#include "base/Limits.h"
#include "base/threads/ThreadMap.h"
#include "dsp/CueCache.h"
#include "dsp/SongPeaks.h"
#include "dsp/SongWindow.h"
#include "services/decks/SongBeats.h"
#include "services/decks/SongListener.h"
#include "services/decks/SongReader.h"
#include "services/decks/SongScan.h"
#include "services/library/StreamScheduler.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace services::decks
{
class SongFeed
{
public:
    static constexpr std::int64_t kChunkFrames = 2048;
    static constexpr std::int64_t kCuePreTaps = 8; // covers DeckSource's kTapsBefore (7) with 1 frame spare

    // `whole`: reads the same song once more, for its picture and beats (null: only what the window decodes).
    SongFeed(std::unique_ptr<SongReader> reader, std::shared_ptr<dsp::SongWindow> window,
             std::unique_ptr<SongListener> whole = {})
        : reader_(std::move(reader)), window_(std::move(window)), safeFrames_(reserveFrames()),
          whole_(std::move(whole)),
          peaks_(reader_->frames(), SongScan::framesPerColumn(reader_->frames(), reader_->sampleRate())),
          grid_(std::make_shared<dsp::SongGrid>()),
          beats_(*grid_, peaks_.count(), peaks_.framesPerColumn(), reader_->sampleRate()),
          windowScan_(peaks_, reader_->sampleRate()), wholeScan_(peaks_, reader_->sampleRate(), &beats_),
          chunk_(static_cast<std::size_t>(2 * kChunkFrames))
    {
        desiredCues_.fill(-1);
        cachedCues_.fill(-1);
    }

    enum class Need
    {
        Nothing, // the window is full, or the song is decoded to its end
        More,    // reading ahead
        Now      // the playhead is close to the last decoded frame
    };
    // The streamer's thread (tests: any one thread): answers a request for another place, then decodes one chunk.
    Need serve() noexcept;
    // Another place is asked for, or the playhead is close to the last decoded frame.
    bool urgent() const noexcept;
    bool ample() const noexcept { return window_->ahead() >= window_->capacity() / 2; } // it can wait
    // Reads a chunk for the picture. False: nothing is left to read.
    bool picture() noexcept;
    // Scheduler thread only. Keep the first grid estimate bounded even for music without a steady beat.
    bool needsIntro() const noexcept { return whole_ && scanned_ < static_cast<std::int64_t>(12 * sampleRate()); }
    bool buffered() const noexcept
    {
        return over_ || window_->playableAhead() >= 3 * safeFrames_ || window_->ahead() >= window_->capacity() / 4 * 3;
    }
    // Message thread: updates the desired main CUE (slot 0) and hot cues (slots 1..16) to pre-warm into CueCache.
    void setCues(std::int64_t mainCue, const std::array<std::int64_t, base::kPads>& hotCues) noexcept;
    // StreamScheduler thread only (single writer to CueCache): decodes one chunk toward the next uncached cue slot.
    // Closes the lazy cue reader once all 17 slots match. Returns true if work was performed.
    bool prewarmCue() noexcept;

    dsp::SongWindow& window() const noexcept { return *window_; }
    const std::shared_ptr<dsp::SongWindow>& sharedWindow() const noexcept { return window_; }
    const std::shared_ptr<dsp::CueCache>& sharedCueCache() const noexcept { return cueCache_; }
    const dsp::SongPeaks& peaks() const noexcept { return peaks_; }
    const std::shared_ptr<dsp::SongGrid>& grid() const noexcept { return grid_; } // its beats; the second reader's too
    // Before the streamer has it: the picture and the beats of a song that was read through before.
    dsp::SongPeaks& peaksToRestore() noexcept { return peaks_; }
    void restore(const dsp::BeatGrid& grid) noexcept
    {
        grid_->publish(grid);
        whole_.reset();
        beats_.release();
        analysed_.store(true, std::memory_order_release);
    }
    // The whole song has been read: its picture and its beats stay as they are.
    bool analysed() const noexcept { return analysed_.load(std::memory_order_acquire); }
    SongMarkers markers() const noexcept { return analysed() ? beats_.markers() : SongMarkers {}; }
    // … or could not be, because the file could not: a pulled stick.
    bool cutOff() const noexcept { return cutOff_.load(std::memory_order_relaxed); }
    // The file could not be read on (a pulled stick, a damaged file): the song ends where the window does.
    bool failed() const noexcept { return failed_.load(std::memory_order_relaxed); }
    std::int64_t frames() const noexcept { return reader_->frames(); }
    double sampleRate() const noexcept { return reader_->sampleRate(); }

private:
    std::unique_ptr<SongReader> reader_; // the streamer's thread, once added
    std::shared_ptr<dsp::SongWindow> window_;
    const std::int64_t safeFrames_;
    std::unique_ptr<SongListener> whole_; // null once it is through
    std::shared_ptr<dsp::CueCache> cueCache_ = std::make_shared<dsp::CueCache>();
    std::mutex cueMutex_;
    std::array<std::int64_t, dsp::CueCache::kMaxSlots> desiredCues_ {};
    std::atomic<std::uint32_t> cueGen_ {0};
    // StreamScheduler thread only:
    std::array<std::int64_t, dsp::CueCache::kMaxSlots> cachedCues_ {};
    std::uint32_t cueSeenGen_ = 0;
    std::uint32_t cueDoneGen_ = 0;
    std::unique_ptr<SongReader> cueReader_;
    std::vector<std::int16_t> cueBuf_;
    int cueSlot_ = -1;
    std::int64_t cueStart_ = 0;
    int cueTarget_ = 0;
    int cueFilled_ = 0;
    dsp::SongPeaks peaks_;
    const std::shared_ptr<dsp::SongGrid> grid_;
    SongBeats beats_;
    SongScan windowScan_, wholeScan_;
    // The least audio ahead of the playhead before a feed is served without a pause.
    std::int64_t reserveFrames() const noexcept;

    std::vector<std::int16_t> chunk_;
    std::int64_t scanned_ = 0; // frames heard in order by the background reader
    std::int64_t held_ = 0; // frames in chunk_, not in the window yet while read_
    bool read_ = false;
    bool over_ = false; // nothing comes after what the window has
    std::atomic<bool> failed_ {false}, analysed_ {false}, cutOff_ {false};
};

class DeckStreamer final : public services::library::StreamScheduler::Client
{
public:
    static constexpr std::int64_t kLookNs = 10'000'000; // between looks for a request while there is nothing to do
    static constexpr double kSafeSeconds = 1.0; // of audio ahead of a playhead (SongFeed::reserveFrames)
    static constexpr float kBusyLoad = 0.7f;    // of the audio thread's time: longer rests from there on

    // Shares an existing StreamScheduler (no extra thread spawned).
    explicit DeckStreamer(services::library::StreamScheduler& scheduler);
    // Standalone / tests: owns a StreamScheduler running on the ThreadMap's Role::Stream thread.
    explicit DeckStreamer(const base::threads::ThreadMap& map);
    ~DeckStreamer() override;
    DeckStreamer(const DeckStreamer&) = delete;
    DeckStreamer& operator= (const DeckStreamer&) = delete;

    const std::shared_ptr<dsp::StreamWake>& wakeWord() const noexcept { return scheduler_->wakeWord(); }
    void add(std::shared_ptr<SongFeed> feed);
    void remove(const SongFeed* feed);
    // How much of its time the audio thread needs, 1 = all of it.
    void setAudioLoad(float load) noexcept { scheduler_->setAudioLoad(load); }

    // StreamScheduler::Client (scheduler thread only):
    void adopt(std::int64_t nowMs) noexcept override;
    bool hasUrgent() const noexcept override;
    bool serveUrgent(std::int64_t nowMs) noexcept override;
    bool serveAhead(std::int64_t nowMs) noexcept override;
    bool servePrewarm(std::int64_t nowMs) noexcept override;
    bool serveBackground(std::int64_t nowMs) noexcept override;
    bool wantsPoll(std::int64_t nowMs) const noexcept override;

private:
    std::unique_ptr<services::library::StreamScheduler> ownScheduler_; // destroyed after removeClient(this)
    services::library::StreamScheduler* scheduler_ = nullptr;
    std::mutex mutex_;
    std::vector<std::shared_ptr<SongFeed>> feeds_;
    std::uint32_t version_ = 0; // of feeds_
    // Scheduler thread only:
    std::vector<std::shared_ptr<SongFeed>> active_;
    std::uint32_t seen_ = 0;
    std::size_t urgentCursor_ = 0;
    std::size_t aheadCursor_ = 0;
    std::size_t cueCursor_ = 0;
    std::size_t pictureCursor_ = 0;
    unsigned aheadChunks_ = 0;
    bool pictureChunk(bool introOnly) noexcept;
};
} // namespace services::decks
