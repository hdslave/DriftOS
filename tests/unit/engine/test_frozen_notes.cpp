// A frozen track's note recordings (engine/sources/FrozenNotes), driven directly. A soft STOP releases each note as
// the live instrument does: a note whose recording ends at its Off (no tail) ends; one with a tail plays it.
#include "engine/sources/FrozenNotes.h"

#include "dsp/SampleBuffer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace
{
using engine::kBlockFrames;

constexpr int kNote = 4000;   // frames recorded
constexpr int kPhrase = 8000; // the pattern, in the print's frames

// One note recorded at a constant level, `tail` frames of it after its Off.
struct Take
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer;
    std::vector<model::FrozenHit> hits;
    explicit Take(int tail) : buffer(dsp::allocateSampleBuffer(kNote, 2, 44100.0))
    {
        REQUIRE(buffer);
        for (int c = 0; c < 2; ++c)
            std::fill_n(dsp::writableChannel(buffer.get(), c), kNote, 0.5f);
        model::FrozenHit hit;
        hit.length = kNote;
        hit.release = kNote - tail;
        hits.push_back(hit);
    }
};

// Plays the take's note from the top for `blocks` blocks, then a soft STOP: the peak level of each block after it.
std::vector<float> afterStop(const Take& take, int blocks)
{
    engine::sources::FrozenNotes notes;
    std::array<float, kBlockFrames> l{}, r{};
    for (int b = 0; b < blocks; ++b)
    {
        notes.begin(take.hits, {}, take.buffer.get(), 0, kPhrase, static_cast<double>(b * kBlockFrames), 1.0, b == 0,
                    false);
        if (b == 0)
        {
            engine::notes::NoteEvent on;
            on.kind = engine::notes::NoteKind::On;
            on.source = engine::notes::NoteSource::Sequencer;
            on.noteId = 7;
            notes.event(on);
        }
        l.fill(0.5f); // the print: the same note
        r.fill(0.5f);
        notes.finish(l.data(), r.data());
    }
    REQUIRE(notes.release());
    std::vector<float> peaks;
    for (int b = 0; b < 8; ++b)
    {
        l.fill(0.0f); // the print stops at once
        r.fill(0.0f);
        notes.finish(l.data(), r.data());
        float m = 0.0f;
        for (const float v : l)
            m = std::max(m, std::abs(v));
        peaks.push_back(m);
    }
    return peaks;
}
} // namespace

TEST_CASE("frozen notes: a soft STOP ends a note recorded without a tail and plays a recorded one", "[engine][freeze]")
{
    // STOP 640 frames into the 4000-frame note.
    const auto bare = afterStop(Take(0), 10);
    CHECK(bare[0] > 0.0f);  // it fades over the cut fade (128 frames) ...
    CHECK(bare[2] == 0.0f); // ... and is over
    CHECK(bare.back() == 0.0f);
    const auto tailed = afterStop(Take(2000), 10);
    CHECK(tailed.back() == Catch::Approx(0.5f)); // its recorded release plays on
}
