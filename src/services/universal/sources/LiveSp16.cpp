// UNIVERSAL PROJECT LOADING › LiveSP16 alone (github.com/labestiaroot/livesp16; revision in upstreams.tsv). What
// LiveSP16 writes that freesp16 does not:
//
//   SliceSettings 4   SLICE COLOUR: a palette index 0–15 per slice, −1 = automatic (here padOffset 4, the stock AREA
//                     in slices, an integer). This app's port of it is SliceSettings 6, with the same values; LiveSP16
//                     reads only the lowest four bits of an index, so that is what moves. LiveSP16 keeps this app's 6
//                     unread, so its own colours replace it; with none of its own (no 4) the 6 stays.
//
// LiveSP16 writes no Pattern 6 (XFADER groups), no TRACK LENGTH and no effect past PLUGIN (14). A part it saved (its
// folder) plays here as it played there: what freesp16 had saved and LiveSP16 kept unread, TRACK LENGTH and DIRECT OUT
// 3–12, is dropped (Freesp16.cpp, Saver::LiveSp16), and an effect past PLUGIN, which it played dry, is OFF
// (liveSp16Effects), each with a note. XFADER groups are kept: they are this app's too, and change nothing until the
// crossfader moves (its position is not saved).
#include "model/Enums.h"
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;

constexpr int kTheirSliceColours = 4; // SliceSettings
} // namespace

void liveSp16Trace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int, const Value& track)
                   {
                       if (const auto* slices = raw::at(track, tag<&model::Track::slices>()))
                           if (const auto* colours = raw::at(*slices, kTheirSliceColours))
                               trace.liveSp16 |= colours->isArray(); // padOffset here (an integer)
                   });
}

void liveSp16Raw(int chunk, Value& v, Report& report)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int track, Value& t)
                   {
                       auto* slices = raw::at(t, tag<&model::Track::slices>());
                       const auto* colours = slices != nullptr ? raw::at(*slices, kTheirSliceColours) : nullptr;
                       if (colours == nullptr || ! colours->isArray())
                           return;
                       store::cbor::Array ours;
                       bool set = false;
                       for (const auto& c : colours->asArray())
                       {
                           const bool own = c.isInt() && c.asInt() >= 0;
                           ours.emplace_back(static_cast<long long>(own ? (c.asInt() & (model::kPaletteColours - 1)) : -1));
                           set |= own;
                       }
                       raw::erase(*slices, kTheirSliceColours);
                       if (raw::erase(*slices, tag<&model::SliceSettings::colours>()))
                           report.add(Severity::Info, trackWhere(chunk, track),
                                      "SLICE COLOUR: LiveSP16's replace the ones this app had saved");
                       if (set)
                           slices->set(tag<&model::SliceSettings::colours>(), Value(std::move(ours)));
                   });
}

void liveSp16Scene(model::Scene&, int, Report&)
{
    // No law of LiveSP16's own differs from freesp16's (Freesp16Family.cpp has the shared ones).
}
} // namespace services::universal::sources
