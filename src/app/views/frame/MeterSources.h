// The signals MASTER METER's METER and OSCILLOSCOPE's inputs pick, between the GUI's names and the engine's.
#pragma once

#include "app/SettingsValues.h"
#include "engine/mix/MasterMeter.h"
#include "gui/screens/mixer/MasterMeterParams.h"

#include <algorithm>

namespace app::frame
{
// DRIFTNET is taken where NETWORK MASTER (driftnet.master, POST DSI or PRE DSI) takes it.
inline engine::mix::MeterSource meterSourceOf(gui::screens::MeterOutput o, const SettingsValues* settings)
{
    using engine::mix::MeterSource;
    using gui::screens::MeterSignal;
    switch (o.signal)
    {
    case MeterSignal::DriftNet:
        return settings != nullptr && settings->get("driftnet.master", 0) >= 0.5f ? MeterSource::DriftNetPre
                                                                                 : MeterSource::DriftNetPost;
    case MeterSignal::ExtIn: return MeterSource::ExtIn;
    case MeterSignal::Track: return static_cast<MeterSource>(static_cast<int>(MeterSource::Track1) + o.track - 1);
    case MeterSignal::MainOut: break;
    }
    return MeterSource::MainOut;
}
inline gui::screens::MeterOutput meterSignalOf(engine::mix::MeterSource source) noexcept
{
    using engine::mix::MeterSource;
    using gui::screens::MeterSignal;
    const int track = std::max(static_cast<int>(source) - static_cast<int>(MeterSource::Track1) + 1, 0);
    return {source == MeterSource::MainOut ? MeterSignal::MainOut
            : source == MeterSource::ExtIn ? MeterSignal::ExtIn
            : track > 0                    ? MeterSignal::Track
                                           : MeterSignal::DriftNet,
            track};
}
} // namespace app::frame
