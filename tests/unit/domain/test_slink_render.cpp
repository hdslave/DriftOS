// Optional ARM integration test. SLINK_ROLL_CLAP points to the local SP-16 build.
#include "app/views/track/SlinkReader.h"
#include "engine/BlockContext.h"
#include "engine/seq/PatternData.h"
#include "model/Pattern.h"
#include "model/Track.h"
#include "services/store/ModelCodec.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include <catch_amalgamated.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

TEST_CASE("Slink: compare the CLAP voice with a printed pattern", "[slink][.render]")
{
    using namespace plugin::clap;
    using namespace engine::notes;
    const auto* path = std::getenv("SLINK_ROLL_CLAP");
    if (! path)
        SKIP("Set SLINK_ROLL_CLAP to the ARM plug-in path");
    DsoRegistry registry;
    model::Pattern pattern;
    std::vector<float> renders[2];
    // Integral clock and gate lengths at the SP-16 sample rate.
    const bool swung = GENERATE(false, true);
    constexpr int frames = 6000;
    for (int pass = 0; pass < 2; ++pass)
    {
        auto result = Instance::create(registry, path, std::string(app::track::slink::id), Role::Instrument);
        REQUIRE(result.ok());
        auto& inst = *result.value();
        if (swung)
        {
            REQUIRE(inst.setValue(8, 1));
            REQUIRE(inst.setValue(22, 0.625));
        }
        domain::slink::Score score;
        REQUIRE(app::track::slink::read(inst.plugin(), score));
        REQUIRE(score.precise);
        if (! pass)
        {
            model::Track track;
            auto report = domain::slink::print(pattern, track, 0, 16, 0, score, {});
            REQUIRE(report.written > 0);
            namespace store = services::store;
            auto bytes = store::cbor::encode(store::toCbor(pattern));
            auto decoded = store::cbor::decode(bytes);
            REQUIRE(decoded.ok());
            model::Pattern loaded;
            store::DecodeReport warnings;
            store::fromCbor(decoded.value(), loaded, warnings);
            REQUIRE(loaded == pattern);
            pattern = std::move(loaded);
        }
        const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)>
            image(engine::seq::buildPattern(pattern), engine::seq::destroyPattern);
        REQUIRE(inst.activate(44100).ok());
        if (pass)
            REQUIRE(inst.setValue(app::track::slink::mode, 1));
        engine::BlockContext ctx;
        ctx.bpm = 110.25;

        float left[engine::kBlockFrames] {}, right[engine::kBlockFrames] {};
        // Deliver the host's mode change before the first note (both are time zero events).
        inst.process(ctx, nullptr, nullptr, left, right);
        ctx.playing = true;
        for (int pos = 0; pos < frames * 16; pos += ctx.frames)
        {
            ctx.startedThisBlock = pos == 0;
            ctx.ppqStart = pos / (4.0 * frames);
            ctx.ppqEnd = (pos + ctx.frames) / (4.0 * frames);
            if (pass)
                for (int i = 0; i < 16; ++i)
                {
                    const auto& cell = pattern.cells[0][static_cast<std::size_t>(i)];
                    if (cell.empty())
                        continue;
                    const int start = i * frames + cell.offset * frames / 48;
                    const int duration = static_cast<int>(std::lround(pattern.lock(i, 0, model::LockSlot::MidiLength)->value * frames));
                    for (int time : {start, start + duration})
                    {
                        if (time < pos || time >= pos + ctx.frames)
                            continue;
                        NoteEvent event;
                        event.source = NoteSource::Sequencer;
                        event.noteId = i + 1;
                        event.semitones = static_cast<std::int8_t>(pattern.lock(i, 0, model::LockSlot::MidiNote)->value - 60);
                        event.velocity = cell.velocity;
                        event.frame = static_cast<std::uint8_t>(time - pos);
                        event.locks = image->lockOf(image->cells[static_cast<std::size_t>(i)][0]);
                        event.kind = time == start ? NoteKind::On : NoteKind::Off;
                        inst.pushNote(event);
                    }
                }
            inst.process(ctx, nullptr, nullptr, left, right);
            auto& audio = renders[pass];
            audio.insert(audio.end(), left, left + std::min(ctx.frames, frames * 16 - pos));
            ++ctx.blockIndex;
        }
    }
    REQUIRE(*std::max_element(renders[0].begin(), renders[0].end()) > 0.01f);
    const auto mismatch = std::mismatch(renders[0].begin(), renders[0].end(), renders[1].begin());
    CHECK(std::distance(renders[0].begin(), mismatch.first) == 16 * frames);
}
