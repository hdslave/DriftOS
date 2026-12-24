// A stock step has one velocity, one length in quarter steps and four notes that start together. What a DriftOS step
// holds beyond that (each note's own velocity, length and start, NOTE5–NOTE8, STRUM, an exact length, BANK and PROGRAM)
// is in the project sidecar, which belongs to one state of the stock project. The marks below let a step get it back on
// its own: an edit made in the stock software costs only the steps whose notes it changed.
#pragma once

#include "model/Project.h"
#include "services/store/Cbor.h"

namespace services::interop::sp16
{
// LENGTH and the notes' own lengths: they are absolute, so a LENGTH edited in the stock software replaces them all.
bool stepLength(model::LockSlot slot) noexcept;
// A length that quarter steps cannot say.
bool exactLength(const model::StepLock& lock) noexcept;

// Every step of `extras` that holds such values, with the notes and LENGTH that `stock` (the project as read from the
// stock file) has there: place, mark, place, mark...
store::cbor::Array noteSteps(const model::Project& extras, const model::Project& stock);

// Gives the values back to each step of `project`, a stock project read again, that still plays the same notes. Own
// and exact lengths also need the LENGTH the step had. Returns the number of steps.
int restoreNoteSteps(const store::cbor::Value& steps, const model::Project& extras, model::Project& project);
} // namespace services::interop::sp16
