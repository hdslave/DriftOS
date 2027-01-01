#include "plugin/clap/Steps.h"

#include "base/TrackPalette.h"
#include "plugin/clap/Instance.h"

namespace plugin::clap
{
const sixteen_plugin_steps_t* Steps::extension() const noexcept
{
    const auto* e = static_cast<const sixteen_plugin_steps_t*>(owner_.extension(SIXTEEN_EXT_STEPS));
    return e != nullptr && e->struct_size >= sizeof(*e) && e->version >= SIXTEEN_STEPS_VERSION && e->changed != nullptr
               ? e
               : nullptr;
}

void Steps::offer(StepSource* source) noexcept
{
    source_ = source;
    plugin_ = source != nullptr ? extension() : nullptr;
    focus_ = source != nullptr
                 ? static_cast<const sixteen_plugin_step_focus_t*>(owner_.extension(SIXTEEN_EXT_STEP_FOCUS))
                 : nullptr;
    telling_ = source != nullptr;
}

void Steps::frame()
{
    if (plugin_ == nullptr)
        return;
    sixteen_steps_info_t now {};
    now.struct_size = sizeof(now);
    if (! source_->info(now) || (! telling_ && now.serial == told_ && now.playing == toldPlaying_))
        return;
    telling_ = false;
    told_ = now.serial;
    toldPlaying_ = now.playing;
    plugin_->changed(owner_.plugin());
}

bool Steps::focus(sixteen_step_focus_t& out) const
{
    if (focus_ == nullptr || focus_->struct_size < sizeof(*focus_) || focus_->version < SIXTEEN_STEP_FOCUS_VERSION ||
        focus_->get == nullptr)
        return false;
    out = {};
    out.struct_size = sizeof(out);
    return focus_->get(owner_.plugin(), &out) && out.struct_size >= sizeof(out) &&
           out.colour < base::kTrackColours && out.key < 128 && ((out.keys[out.key / 64] >> (out.key % 64)) & 1u) != 0;
}

bool Steps::keeps(int played, int held) const
{
    const auto* e = extension();
    return e != nullptr && e->keeps != nullptr && e->keeps(owner_.plugin(), played, held);
}
} // namespace plugin::clap
