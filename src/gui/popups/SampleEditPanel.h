// EDIT on SAMPLING/EDIT (popup id `sampling.editList`, UID-781): BAR and BPM of the selection, then every edit of it as a
// key large enough for a finger.
//   BAR, BPM   as on the stock unit the one set last is held (accent) and the other follows the selection's length. Keys
//              ÷2 · − · + · ×2 (− and + repeat while held). They set the track tempo in place. AUTO BPM restores
//              metadata or estimation. File edits also write the tempo beside the new audio.
//   edits      one tap runs the edit and closes the panel, so its result is seen at once; UNDO takes it back.
//   rotary     moves the focus, its push runs an edit or takes hold of BAR / BPM (then a turn changes it: BAR by a
//              quarter, BPM by 1; SHIFT: a hundredth, a tenth); BACK lets go, then closes.
#pragma once

#include "gui/core/Popup.h"

#include <memory>

namespace gui::popups
{
std::unique_ptr<PopupWidget> sampleEditPanel(ScreenHost&);
} // namespace gui::popups
