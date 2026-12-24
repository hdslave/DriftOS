#include "services/store/ProjectCopy.h"

#include "edit/CommandBus.h"
#include "edit/DeepSize.h"
#include "model/Project.h"
#include "model/Reflect.h"

#include <cassert>
#include <limits>
#include <type_traits>

namespace services::store
{
namespace
{
constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t kTracks = base::kTracks, kPatterns = base::kPatterns;
constexpr std::size_t kParts = kTracks + kPatterns + 1; // of a scene: each track, each pattern, the rest

// Copies every member but those of the types Left. Returns the heap memory they hold.
template <typename S, typename... Left>
std::size_t copyFields(S& to, const S& from)
{
    std::size_t bytes = edit::heapBytes(from.unknown);
    model::forEachField<S>(
        [&](const auto& field)
        {
            using T = typename std::decay_t<decltype(field)>::Type;
            if constexpr (! (std::is_same_v<T, Left> || ...))
            {
                to.*(field.member) = from.*(field.member);
                bytes += edit::heapBytes(from.*(field.member));
            }
        });
    to.unknown = from.unknown;
    return bytes;
}

// Copies one part and returns its size.
std::size_t copyPart(model::Scene& to, const model::Scene& from, std::size_t part)
{
    if (part < kTracks)
    {
        to.tracks[part] = from.tracks[part];
        return edit::deepSize(from.tracks[part]);
    }
    part -= kTracks;
    if (part < kPatterns)
    {
        to.patterns[part] = from.patterns[part];
        return edit::deepSize(from.patterns[part]);
    }
    return sizeof(model::Scene) - sizeof(model::Scene::tracks) - sizeof(model::Scene::patterns) +
           copyFields<model::Scene, decltype(model::Scene::tracks), decltype(model::Scene::patterns)>(to, from);
}
} // namespace

ProjectCopy::ProjectCopy(const edit::CommandBus& bus) : bus_(bus), project_(std::make_unique<model::Project>())
{
    copied_.fill(kNever);
}

ProjectCopy::~ProjectCopy() = default;

bool ProjectCopy::current(std::size_t scene) const noexcept
{
    return copied_[scene] == bus_.sceneRevisions()[scene].scene;
}

bool ProjectCopy::step()
{
    if (lent_)
        return true;
    for (std::size_t bytes = 0; scene_ < copied_.size();)
    {
        if (part_ == 0 && current(scene_))
        {
            ++scene_;
            continue;
        }
        if (bytes >= kPieceBytes)
            return false;
        if (part_ == 0)
            from_ = bus_.sceneRevisions()[scene_].scene;
        bytes += copyPart(project_->scenes[scene_], bus_.project().scenes[scene_], part_);
        if (++part_ < kParts)
            continue;
        copied_[scene_] = from_; // behind already when it was edited since: a revision never comes back
        part_ = 0;
        ++scene_;
    }
    return true;
}

std::shared_ptr<const model::Project> ProjectCopy::take()
{
    const auto& project = bus_.project();
    if (lent_) // still being read
        return std::make_shared<const model::Project>(project);
    for (std::size_t s = 0; s < copied_.size(); ++s)
        if (! current(s))
        {
            project_->scenes[s] = project.scenes[s];
            copied_[s] = bus_.sceneRevisions()[s].scene;
        }
    (void) copyFields<model::Project, decltype(model::Project::scenes)>(*project_, project);
    assert(*project_ == project && "an edit changed a scene without saying so");
    scene_ = part_ = 0;
    lent_ = true;
    return {project_.get(),
            [this](const model::Project*)
            {
                lent_ = false;
                release();
            }};
}

void ProjectCopy::release() noexcept
{
    if (lent_)
        return;
    scene_ = part_ = 0;
    for (std::size_t s = 0; s < copied_.size(); ++s)
        for (auto& track : project_->scenes[s].tracks)
            if (track.plugin.frozen)
            {
                track.plugin.frozen.reset();
                copied_[s] = kNever;
            }
}
} // namespace services::store
