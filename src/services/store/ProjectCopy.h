// The copy of the project a background save is written from (Autosave, and SAVE in app::Document), kept from one save
// to the next: a save copies only the scenes changed since the last one. Copied in one go, a whole project (3.7 MB read
// and as much written) takes the shared cache and the memory bus from the audio thread for tens of blocks. So step()
// copies one small piece, for the UI loop to call once a frame while music plays.
//
// A scene is current while its revision (CommandBus::sceneRevisions) is the one it was copied at. step() goes through
// the scenes that are not, once. take() then copies what is still behind, a scene edited meanwhile, and everything
// outside the scenes: what it returns always equals the project at that moment.
//
// Between saves the copy holds no freeze recording: its working file stays on the disk while anything holds it.
//
// UI thread only. The thread that writes the save reads what take() returned.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace edit
{
class CommandBus;
}
namespace model
{
struct Project;
}

namespace services::store
{
class ProjectCopy
{
public:
    explicit ProjectCopy(const edit::CommandBus& bus);
    ~ProjectCopy();
    ProjectCopy(const ProjectCopy&) = delete;
    ProjectCopy& operator= (const ProjectCopy&) = delete;

    // Of the model, read once and written once by a step. A larger track or pattern is a piece of its own.
    static constexpr std::size_t kPieceBytes = 48 * 1024;

    // Copies the next piece. True when every scene has had its turn (take() has little left to copy).
    bool step();
    // The project as it is now. One save at a time: drop it (on this thread) before the next step() or take().
    std::shared_ptr<const model::Project> take();
    // No save follows the steps made so far: lets go of the recordings they copied.
    void release() noexcept;

private:
    bool current(std::size_t scene) const noexcept;

    const edit::CommandBus& bus_;
    std::unique_ptr<model::Project> project_;
    std::array<std::uint64_t, base::kScenes> copied_ {}; // the revision each scene was copied at
    std::size_t scene_ = 0, part_ = 0;                   // where the next step starts
    std::uint64_t from_ = 0;                             // the revision the scene under way began at
    bool lent_ = false;
};
} // namespace services::store
