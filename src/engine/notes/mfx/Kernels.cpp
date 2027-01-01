// The MIDI FX kernels by type (ported from tristantinus's SP-16 APP, its own code): an explicit list, as
// fx/EffectRegistry does for the audio effects (no static registration).
#include "engine/notes/mfx/Core.h"
#include "engine/notes/mfx/effects/Performance.h"
#include "engine/notes/mfx/effects/Arp.h"
#include "engine/notes/mfx/effects/Echo.h"
#include "engine/notes/mfx/effects/Gate.h"
#include "engine/notes/mfx/effects/Pitch.h"
#include "engine/notes/mfx/effects/Ratchet.h"
#include "engine/notes/mfx/effects/Shift.h"
#include "engine/notes/mfx/effects/Swing.h"
#include "engine/notes/mfx/effects/Velocity.h"

namespace engine::notes::mfx
{
const Kernel* kernel(fxp::Type t) noexcept
{
    switch (t)
    {
        case fxp::Type::Gate: return &gatefx::kernel();
        case fxp::Type::Velocity: return &velfx::kernel();
        case fxp::Type::Shift: return &shiftfx::kernel();
        case fxp::Type::Echo: return &echofx::kernel();
        case fxp::Type::Arp: return &arpfx::kernel();
        case fxp::Type::Ratchet: return &ratchetfx::kernel();
        case fxp::Type::Swing: return &swingfx::kernel();
        case fxp::Type::Pitch: return &pitchfx::kernel();
        case fxp::Type::Harmonize: return &performance::effect<fxp::Type::Harmonize>();
        case fxp::Type::Quantize: return &performance::effect<fxp::Type::Quantize>();
        case fxp::Type::Strum: return &performance::effect<fxp::Type::Strum>();
        case fxp::Type::Humanize: return &performance::effect<fxp::Type::Humanize>();
        case fxp::Type::Chance: return &performance::effect<fxp::Type::Chance>();
        case fxp::Type::Stack: return &performance::effect<fxp::Type::Stack>();
        case fxp::Type::Play: return &performance::effect<fxp::Type::Play>();
        case fxp::Type::Delay: return &performance::effect<fxp::Type::Delay>();
        case fxp::Type::Grid: return &performance::effect<fxp::Type::Grid>();
        case fxp::Type::None: break;
    }
    return nullptr;
}
} // namespace engine::notes::mfx
