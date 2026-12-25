// WRITE STEPS and the previews of a DRUM MACHINE track (GenerateContext.h): each step holds the drums that strike there
// as its notes. Message thread only.
#pragma once

#include "domain/GenerateContext.h"

namespace domain
{
// The strokes written in a pattern, as the engine folds them, and the role of each track that has some.
engine::seq::KitSteps writtenSteps(const model::Project&, const model::Scene&, const model::Pattern&, int maxSteps,
                                   std::array<engine::seq::GenSpec, base::kTracks>& tracks);
// Writes the kit into the track's steps of `next`, from the first grid point `cycle` of its loop on. A note keeps its
// own velocity and start. RETRIG repeats a whole step, so a roll beside other drums becomes notes of the steps around
// it, where the drum itself does not play. How many steps changed.
int writeKit(model::Pattern& next, const GenerateContext&, const engine::seq::GenPosition&, engine::seq::GenClock cycle,
             bool oddStart, double stepScale, int maxSteps);
// A tap on a drum's step: its note joins the step or leaves it. In GATE a written step opens every drum, so the tap
// clears the whole step. False: nothing to write, as for a drum the instrument does not have.
bool toggleKitStep(edit::CommandBus&, TrackPattern, int step, int drum, model::Trig entry);
} // namespace domain
