#include "plugin/clap/Steps.h"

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

bool Steps::keeps(int played, int held) const
{
    const auto* e = extension();
    return e != nullptr && e->keeps != nullptr && e->keeps(owner_.plugin(), played, held);
}
} // namespace plugin::clap
