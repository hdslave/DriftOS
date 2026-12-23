// A project that stock firmware opened from a DriftOS package, edited and saved. Three projects take part, the same as
// in a merge of source files: the package's own (what stock was given), the saved one, and DriftOS's with its settings.
#pragma once

#include "model/Project.h"

#include <cstddef>

namespace services::interop::sp16
{
// What two projects have in common, beyond an empty project, colours and which samples they use: how many values, and
// which part of the smaller project that is (0–1), so neither deleted nor added parts count.
struct InCommon
{
    std::size_t values = 0;
    double share = 0.0;
    bool atLeast(const InCommon& least) const noexcept { return values >= least.values && share >= least.share; }
};

// Both as asStockSaves (ProjectSidecar.h) leaves them.
InCommon inCommon(const model::Project& package, const model::Project& saved);

// How many such values a project holds.
std::size_t contentOf(const model::Project& project);

// Takes stock's edits into `ours`, DriftOS's project as it was packaged. What stock did not touch stays. A setting that
// only DriftOS has stays with the thing it belongs to and goes when that was replaced: a track of another type, slices
// of another sample, an effect of another type, a chord with other notes, a cleared pattern. A scene or pattern that
// was copied in stock brings its settings along, unless the one it replaced was much the same: that counts as edited.
void takeStockEdits(model::Project& ours, const model::Project& package, const model::Project& saved);
} // namespace services::interop::sp16
