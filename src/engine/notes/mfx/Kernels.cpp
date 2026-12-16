// The MIDI FX kernels by type (ported from tristantinus's SP-16 APP, its own code): an explicit list, as
// fx/EffectRegistry does for the audio effects (no static registration).
#include "engine/notes/mfx/Core.h"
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
        case fxp::Type::None: break;
    }
    return nullptr;
}
} // namespace engine::notes::mfx
