// Single producer on the codec thread. Allocate before streaming and export after join.
#pragma once

#include "base/rt/FaultTally.h"
#include "platform/imx6/boards/Sp16Board.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace platform::imx6
{
enum class CodecRoute : unsigned
{
    Main,
    Phones,
    Send,
    Line,
    Return,
    Count
};
// The fields of the exit report's "audio thread page faults" line, or "unavailable" when the tally never started.
void describePageFaults(const base::rt::FaultTally& faults, char* out, std::size_t size) noexcept;

class CodecTrace
{
public:
    struct Period
    {
        std::uint64_t index = 0;
        std::int64_t captureNs = 0, renderNs = 0, packNs = 0, mainNs = 0, auxNs = 0;
        std::int64_t elapsedNs = 0, cpuNs = -1;
        long queued = -1;
        unsigned faults = 0;                    // routes that failed this period (a mask)
        std::int64_t pageMinor = -1, pageMajor = -1; // the codec thread's page faults this period; -1 = not measured
    } current;
    CodecTrace(int frames, bool capturePcm);
    void fault(CodecRoute route) noexcept;
    void finishPeriod() noexcept;
    // Each record contains only frames accepted by ALSA, in their original packed format.
    void accepted(CodecRoute route, const void* bytes, unsigned frames, bool prime = false) noexcept;
    void report() const;
    bool save(const std::string& parent, const boards::TdmMap& map) const;
    bool retry = false;

private:
    static constexpr unsigned kHistory = 16, kRoutes = static_cast<unsigned>(CodecRoute::Count);
    std::array<Period, kHistory> recent_{};
    struct Incident
    {
        std::array<Period, kHistory> periods;
        unsigned count = 0;
    };
    struct RouteIncidents
    {
        static constexpr unsigned kCapacity = 4;
        std::array<Incident, kCapacity> windows{};
        unsigned count = 0, next = 1; // slot 0 preserves the first incident
        std::uint64_t lastPeriod = 0, suppressed = 0, overwritten = 0;
        const Incident& chronological(unsigned i) const noexcept
        {
            if (i == 0 || count < kCapacity)
                return windows[i];
            // The repeat ring starts at slot 1. When full, next points at its oldest window.
            const unsigned offset = (next - 1) + (i - 1);
            return windows[1 + offset % (kCapacity - 1)];
        }
    };
    std::array<RouteIncidents, kRoutes> incidents_{};
    unsigned cursor_ = 0, count_ = 0;

    struct Chunk
    {
        std::uint64_t period;
        CodecRoute route;
        unsigned frames;
        bool prime, retry;
    };
    std::vector<Chunk> chunks_;
    std::vector<std::int32_t> words_;
    unsigned stride_, next_ = 0, used_ = 0, roomAfterFault_ = 0;
    std::uint64_t stopAfter_ = 0, overwritten_ = 0, overflowFrames_ = 0;
};
} // namespace platform::imx6
