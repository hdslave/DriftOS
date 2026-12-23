#pragma once

#include "domain/Slink.h"

#include <clap/ext/params.h>
#include "plugin/clap/SlinkRoll.h"
#include <string_view>

namespace app::track::slink
{
// SP-16 Slink 0.9.31 CLAP ABI. Read the editor's current seed, not the host automation cache.
constexpr std::string_view id = "com.hdslave.tb-mpc-3-p-0";
constexpr clap_id mode = 20, firstStep = 0x1600;

inline bool read(const clap_plugin* plugin, domain::slink::Score& out)
{
    if (! plugin || ! plugin->desc || plugin->desc->id != id)
        return false;
    const auto* params = static_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
    if (! params || ! params->get_value || ! params->value_to_text)
        return false;
    const auto get = [&](clap_id key, double& value, double lo, double hi)
    {
        return params->get_value(plugin, key, &value) && value >= lo && value <= hi;
    };
    const auto* roll = static_cast<const SlinkRoll*>(plugin->get_extension(plugin, slinkRollId));
    out.precise = roll != nullptr;
    double count, division, reset, glide;
    if (! get(16, count, 1, 32) || ! get(18, division, 0, 9) || ! get(19, reset, 0, 5) ||
        ! get(22, out.swing, 0.5, 0.75) || ! get(23, out.gate, 0.099, 0.951) || ! get(8, glide, 0, 1))
        return false;
    constexpr int bars[] = {0, 1, 2, 4, 8, 0};
    out.count = static_cast<int>(count);
    out.division = static_cast<int>(division);
    out.resetBars = bars[static_cast<int>(reset)];
    out.applet = glide == 0;
    for (unsigned i = 0; i < static_cast<unsigned>(out.count); ++i)
    {
        // Pitch's numeric value is an edit delta. Only the displayed note includes the generator.
        const clap_id base = firstStep + 4 * i;
        char text[32] {};
        double delta, gate, accent, slide;
        if (! get(base, delta, -127, 127) || ! params->value_to_text(plugin, base, delta, text, sizeof text - 1) ||
            ! get(base + 1, gate, 0, 1) || ! get(base + 2, accent, 0, 1) || ! get(base + 3, slide, 0, 1))
            return false;
        out.steps[i] = {domain::slink::midiPitch(text), gate != 0, accent != 0, slide != 0};
        if (roll)
            out.steps[i].fine = roll->readPitch(plugin, i) - (out.steps[i].pitch - 36) * 128;
        if (out.steps[i].pitch < 0 || out.steps[i].fine < -64 || out.steps[i].fine > 64)
            return false;
    }
    return true;
}
}
