// PatternData.Steps / ArrangementData.Sections codecs (research docs/project-format.md "PatternData.Steps",
// "ArrangementData.Sections"; spec sp16-interop.md "Step matrix").
#include "services/interop/sp16/StepMatrix.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace services::interop::sp16;

TEST_CASE("prj steps: the lock word layout [vct:2 | value:22 | idx:8] and the no-lock sentinel", "[services][interop]")
{
    const auto none = LockWord::unpack(0x3f800000u | 6u);
    CHECK(none.empty);
    CHECK(none.value22 == -32768);
    CHECK(none.idx == 6);
    CHECK(none.vct == 0);
    // The research's cross-check: slot-6 locks 8/127 … 11/127 pack to upper fields 8..11 × 16513.
    for (int k = 8; k <= 11; ++k)
    {
        const std::uint32_t w = static_cast<std::uint32_t>(k * kK127) << 8 | 6u;
        const auto l = LockWord::unpack(w);
        CHECK_FALSE(l.empty);
        CHECK(l.value22 == k * kK127);
        CHECK(l.pack() == w);
    }
    LockWord neg;
    neg.value22 = -1200;
    neg.idx = 4;
    neg.vct = 2;
    const auto back = LockWord::unpack(neg.pack());
    CHECK(back.value22 == -1200);
    CHECK(back.vct == 2);
    CHECK(back.idx == 4);
    CHECK_FALSE(back.empty);
    CHECK(kValueFull == 127 * kK127);
}

TEST_CASE("prj steps: 16 x 64 x 152-byte track-major records round-trip at level 6", "[services][interop]")
{
    CHECK(recordIndex(0, 0) == 0);
    CHECK(recordIndex(4, 0) == 4);    // track 1 step 5: right after track 1 step 4
    CHECK(recordIndex(0, 1) == 64);   // track 2 step 1: after the 64 steps of track 1
    CHECK(recordIndex(63, 15) == 1023);
    for (std::size_t k = 0; k < 1024; ++k)
        CHECK(recordIndex(stepOfRecord(k), trackOfRecord(k)) == k);

    std::vector<StepRecord> recs(1024, StepRecord::emptyRecord());
    auto& r = recs[recordIndex(5, 3)]; // step 6, track 4
    r.trigger = 3;
    r.value2 = 5;
    r.typeFlags = 11;
    r.slots[4] = LockWord::unpack(static_cast<std::uint32_t>(-1200 & 0x3fffff) << 8 | 4u);
    CHECK(r.programmed());
    CHECK(r.namesPosition(5, 3));
    CHECK_FALSE(r.namesPosition(3, 5));
    CHECK_FALSE(StepRecord::emptyRecord().programmed());
    const auto raw = encodeStepsRaw(recs);
    REQUIRE(raw.size() == kStepsBytes);
    // offset = track × 9728 + step × 152; the track LE at +0, the step at +4, type at +8, slot 4 at +12 + 16
    const std::size_t at = 3 * 9728 + 5 * 152;
    CHECK(static_cast<int>(raw[at]) == 3);
    CHECK(static_cast<int>(raw[at + 4]) == 5);
    CHECK(static_cast<int>(raw[at + 8]) == 11);
    CHECK(static_cast<int>(raw[at + 12 + 16]) == 4);
    // the step-major position of (6, 4) holds an empty record
    CHECK(static_cast<std::uint8_t>(raw[5 * 2432 + 3 * 152]) == 0x81); // −127
    const auto blob = encodeSteps(recs);
    CHECK(static_cast<int>(blob[0]) == 0x78);
    CHECK(static_cast<int>(blob[1]) == 0x9c);
    auto back = decodeSteps(blob);
    REQUIRE(back);
    CHECK(back.value() == recs);
    CHECK_FALSE(decodeStepsRaw(std::span(raw).first(raw.size() - 1)));
    CHECK_FALSE(decodeSteps(deflateZlib(std::span(raw).first(1000), 6)));
    std::vector<std::byte> bigger(raw);
    bigger.push_back(std::byte {0});
    CHECK_FALSE(decodeSteps(deflateZlib(bigger, 6))); // inflates beyond 155,648 bytes
}

TEST_CASE("prj sections: 999 default records; other sizes decode but are not the default", "[services][interop]")
{
    std::vector<SectionRecord> recs(999);
    CHECK(std::all_of(recs.begin(), recs.end(), [](const SectionRecord& s) { return s.isDefault(); }));
    const auto blob = encodeSections(recs);
    auto back = decodeSections(blob);
    REQUIRE(back);
    CHECK(back.value() == recs);
    recs[3] = {7, 8};
    auto changed = decodeSections(encodeSections(recs));
    REQUIRE(changed);
    CHECK_FALSE(changed.value()[3].isDefault());
    CHECK_FALSE(decodeSections(deflateZlib(std::vector<std::byte>(13), 6)));
}

namespace
{
void put32(std::vector<std::byte>& b, std::size_t at, std::uint32_t v)
{
    for (int k = 0; k < 4; ++k)
        b[at + static_cast<std::size_t>(k)] = static_cast<std::byte>((v >> (8 * k)) & 0xffu);
}

// A raw blob of `layout` with every record empty, then record (track 2, step 5) programmed: main word m = 0x100 + m,
// FX word f = 0x200 + f, and v2's discarded words 0xdeadbeef.
std::vector<std::byte> oldBlob(const StepLayout& l, std::size_t records = 1024)
{
    std::vector<std::byte> b(l.recordBytes * records);
    for (std::size_t k = 0; k < records; ++k)
    {
        const auto at = k * l.recordBytes;
        put32(b, at, static_cast<std::uint32_t>(kEmptyTrigger));
        put32(b, at + 4, static_cast<std::uint32_t>(kEmptyValue2));
        put32(b, at + 8, static_cast<std::uint32_t>(kEmptyTypeFlags));
        for (int w = 0; w < l.mainWordsInFile + kStepFxWords; ++w)
        {
            // The empty word of the slot this file word is read into (FX words: slot 23 + f).
            const int slot = w < l.mainWordsInFile ? w : kLockWords - kStepFxWords + (w - l.mainWordsInFile);
            put32(b, at + 12 + 4 * static_cast<std::size_t>(w),
                  w < l.keptMain || w >= l.mainWordsInFile ? LockWord::none(noneIndex(slot)).pack() : 0xdeadbeefu);
        }
    }
    const auto k = recordIndex(5, 2);
    if (k < records)
    {
        const auto at = k * l.recordBytes;
        put32(b, at, 2);
        put32(b, at + 4, 5);
        put32(b, at + 8, 15);
        for (int m = 0; m < l.mainWordsInFile; ++m)
            put32(b, at + 12 + 4 * static_cast<std::size_t>(m),
                  m < l.keptMain ? 0x100u + static_cast<std::uint32_t>(m) : 0xdeadbeefu);
        for (int f = 0; f < kStepFxWords; ++f)
            put32(b, at + 12 + 4 * static_cast<std::size_t>(l.mainWordsInFile + f), 0x200u + static_cast<std::uint32_t>(f));
    }
    return b;
}
} // namespace

TEST_CASE("prj steps: the three StepData layouts read into the version 3 form", "[services][interop]")
{
    for (const auto& l : kStepLayouts)
    {
        INFO("version " << l.version);
        StepReadInfo info;
        auto r = readSteps(deflateZlib(oldBlob(l), kInnerLevel), l.version, &info);
        REQUIRE(r);
        CHECK(info.bytes == l.blobBytes());
        CHECK(info.missingRecords == 0);
        const auto& rec = r.value()[recordIndex(5, 2)];
        CHECK(rec.namesPosition(5, 2));
        for (int s = 0; s < kLockWords - kStepFxWords; ++s)
            CHECK(rec.slots[static_cast<std::size_t>(s)] ==
                  (s < l.keptMain ? LockWord::unpack(0x100u + static_cast<std::uint32_t>(s))
                                  : LockWord::none(noneIndex(s)))); // slots the version lacks stay empty
        for (int f = 0; f < kStepFxWords; ++f)
            CHECK(rec.slots[static_cast<std::size_t>(kLockWords - kStepFxWords + f)] ==
                  LockWord::unpack(0x200u + static_cast<std::uint32_t>(f)));
        CHECK(r.value()[0] == StepRecord::emptyRecord());
    }
    CHECK(kStepLayouts[0].blobBytes() == 114688u);
    CHECK(kStepLayouts[1].blobBytes() == 188416u);
    CHECK(kStepLayouts[2].blobBytes() == kStepsBytes);
    CHECK_FALSE(readSteps(deflateZlib(oldBlob(kStepLayouts[2]), kInnerLevel), 4));
    CHECK_FALSE(readSteps(asBytes("not zlib"), 3));
}

TEST_CASE("prj steps: short blobs, bad tracks and checkValidity as the firmware does", "[services][interop]")
{
    const auto& v1 = kStepLayouts[0];
    StepReadInfo info;
    // Only the first 200 records: the rest stay empty, no error.
    auto shortRead = readSteps(deflateZlib(oldBlob(v1, 200), kInnerLevel), 1, &info);
    REQUIRE(shortRead);
    CHECK(info.missingRecords == 1024 - 200);
    CHECK(shortRead.value()[recordIndex(5, 2)].programmed()); // record 133 was read

    // A track field outside −127..15 ends the pattern at that record.
    auto bad = oldBlob(v1);
    put32(bad, 10 * v1.recordBytes, 99);
    auto stopped = readSteps(deflateZlib(bad, kInnerLevel), 1, &info);
    REQUIRE(stopped);
    CHECK(info.stoppedAt == 10);
    CHECK_FALSE(stopped.value()[recordIndex(5, 2)].programmed()); // after record 10: never read

    // Steps > 63 and unknown flags are reset; tracks −127..15 pass.
    auto clamp = oldBlob(kStepLayouts[2]);
    const auto at = recordIndex(5, 2) * kRecordBytes;
    put32(clamp, at + 4, 70);
    put32(clamp, at + 8, 3);
    auto c = readSteps(deflateZlib(clamp, kInnerLevel), 3, &info);
    REQUIRE(c);
    CHECK(info.clampedSteps == 1);
    CHECK(info.clampedFlags == 1);
    CHECK(c.value()[recordIndex(5, 2)].value2 == kEmptyValue2);
    CHECK(c.value()[recordIndex(5, 2)].typeFlags == kEmptyTypeFlags);
    StepRecord r = StepRecord::emptyRecord();
    r.typeFlags = 11;
    CHECK_FALSE(checkValidity(r));
}

namespace
{
bool sameInfo(const StepReadInfo& a, const StepReadInfo& b)
{
    return a.version == b.version && a.bytes == b.bytes && a.missingRecords == b.missingRecords &&
           a.stoppedAt == b.stoppedAt && a.clampedTracks == b.clampedTracks && a.clampedSteps == b.clampedSteps &&
           a.clampedFlags == b.clampedFlags && a.trailing == b.trailing;
}

// What a read must give: each record by itself, whatever stands beside it.
std::vector<StepRecord> oneByOne(const std::vector<std::byte>& raw, const StepLayout& l, StepReadInfo& info)
{
    std::vector<StepRecord> out(1024, StepRecord::emptyRecord());
    info = {};
    info.version = l.version;
    info.bytes = raw.size();
    info.trailing = raw.size() > l.blobBytes();
    const auto word = [&raw](std::size_t at)
    {
        std::uint32_t v = 0;
        for (int k = 3; k >= 0; --k)
            v = v << 8 | static_cast<std::uint8_t>(raw[at + static_cast<std::size_t>(k)]);
        return v;
    };
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const auto at = k * l.recordBytes;
        if (at + l.recordBytes > raw.size())
        {
            info.missingRecords = static_cast<int>(out.size() - k);
            break;
        }
        const auto track = static_cast<std::int32_t>(word(at));
        if (track < -127 || track > 15)
        {
            info.stoppedAt = static_cast<int>(k);
            break;
        }
        auto& r = out[k];
        r.trigger = track;
        r.value2 = static_cast<std::int32_t>(word(at + 4));
        r.typeFlags = static_cast<std::int32_t>(word(at + 8));
        for (int s = 0; s < kLockWords; ++s)
            if (const int first = kLockWords - kStepFxWords; s < l.keptMain || s >= first)
                r.slots[static_cast<std::size_t>(s)] = LockWord::unpack(
                    word(at + 12 + 4 * static_cast<std::size_t>(s < first ? s : l.mainWordsInFile + s - first)));
        checkValidity(r, &info);
    }
    return out;
}
} // namespace

TEST_CASE("prj steps: runs of records that are alike read like any others, and the used ones are all there",
          "[services][interop]")
{
    std::uint32_t seed = 7;
    const auto below = [&seed](std::uint32_t n) { return (seed = seed * 1664525u + 1013904223u) / 65536u % n; };
    std::size_t used = 0, plainLocks = 0, clamped = 0, stopped = 0, missing = 0;
    for (int run = 0; run < 90; ++run)
    {
        const auto& l = kStepLayouts[run % 3];
        auto raw = oldBlob(l, run % 7 == 0 ? 900 + below(124) : 1024);
        const auto records = raw.size() / l.recordBytes;
        // Runs of one empty record with a word of its own (a step, flags or a lock), programmed ones between them.
        for (std::uint32_t k = below(200); k < records; k += 1 + below(60))
        {
            const auto what = below(5), length = 1 + below(40), value = below(3) * 40 + below(20);
            const auto slot = below(static_cast<std::uint32_t>(l.mainWordsInFile + kStepFxWords));
            for (std::size_t i = k; i < std::min<std::size_t>(k + length, records); ++i)
            {
                const auto at = i * l.recordBytes;
                if (what == 0)
                    put32(raw, at + 4, value);
                else if (what == 1)
                    put32(raw, at + 8, below(2) != 0 ? 8 : value);
                else if (what == 2)
                    put32(raw, at + 12 + 4 * slot, 0x100u + value);
                else if (what == 3 && i % 3 == 0)
                    put32(raw, at, value % 16);
                else if (what == 4 && i % 5 == 0)
                    put32(raw, at, static_cast<std::uint32_t>(-1 - static_cast<std::int32_t>(value)));
            }
        }
        if (run % 11 == 5)
            put32(raw, (records - 1 - below(300)) * l.recordBytes, 16 + below(9));
        if (run % 13 == 3)
            raw.resize(raw.size() + 40, std::byte {1});
        INFO("run " << run << ", version " << l.version);
        StepReadInfo want, whole, some;
        const auto expected = oneByOne(raw, l, want);
        const auto blob = deflateZlib(raw, kInnerLevel);
        const auto all = readSteps(blob, l.version, &whole);
        REQUIRE(all);
        CHECK(all.value() == expected);
        CHECK(sameInfo(whole, want));
        const auto few = readUsedSteps(blob, l.version, &some);
        REQUIRE(few);
        CHECK(sameInfo(some, want));
        auto next = few.value().begin();
        for (std::size_t k = 0; k < expected.size(); ++k)
            if (const auto& r = expected[k]; r.programmed() || r.hasLocks())
            {
                REQUIRE(next != few.value().end());
                CHECK(next->index == k);
                CHECK(next->locks == r.hasLocks());
                CHECK(next->record == r);
                plainLocks += ! r.programmed();
                ++used;
                ++next;
            }
        CHECK(next == few.value().end());
        clamped += static_cast<std::size_t>(want.clampedTracks + want.clampedSteps + want.clampedFlags);
        stopped += want.stoppedAt >= 0;
        missing += want.missingRecords > 0;
    }
    CHECK(used > 1000); // the runs hold what they are for
    CHECK(plainLocks > 100);
    CHECK(clamped > 100);
    CHECK(stopped > 3);
    CHECK(missing > 3);
    CHECK_FALSE(readUsedSteps(deflateZlib(oldBlob(kStepLayouts[2]), kInnerLevel), 4));
    CHECK_FALSE(readUsedSteps(asBytes("not zlib"), 3));
}
