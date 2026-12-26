// A folder of SAVE TO's that a worker writes a file into. A stick that can come out while DriftOS runs is held open
// through the write: another stick put in its place is never written, and a file that went out with the stick is a
// failure, not "Saved". Any other folder is written as it is.
#pragma once

#include "app/SavePlace.h"
#include "base/Result.h"
#include "base/os/File.h"

#include <filesystem>
#include <string>
#include <utility>

namespace app
{
class SaveFolder
{
public:
    static constexpr const char* kWentOut = "The USB stick went out before the file was written";

    SaveFolder(const SavePlace& place, std::filesystem::path folder) : folder_(std::move(folder)) // message thread
    {
        const auto now = place.at(folder_);
        problem_ = now.problem;
        if (! now.stick)
            return;
        stick_ = now.root;
        if (const auto open = base::os::OpenDirectory::open(stick_.string()))
            identity_ = open->identity();
        else
            problem_ = SavePlace::kNoStick; // it has just gone
    }

    const std::string& problem() const noexcept { return problem_; } // why nothing can be written there; empty: it can

    // For what is written by the folder's own name: before and after, whether it is still there.
    base::Result<void> check() const // any thread
    {
        if (! problem_.empty())
            return base::Result<void>::failure(problem_);
        if (! stick_.empty())
            if (const auto held = open(); ! held)
                return held.error();
        return {};
    }

    // write(folder) makes a file or a folder in the folder it is given, and returns it. Here it has its lasting name.
    template <class Write>
    base::Result<std::filesystem::path> write(Write&& write) const // any thread
    {
        using R = base::Result<std::filesystem::path>;
        if (! problem_.empty())
            return R::failure(problem_);
        if (stick_.empty())
            return write(folder_);
        const auto held = open();
        if (! held)
            return held.error();
        const std::filesystem::path root = held->path();
        auto made = write(root / folder_.lexically_relative(stick_));
        if (! made)
            return made;
        if (const auto still = open(); ! still)
            return still.error();
        return stick_ / made->lexically_relative(root);
    }

private:
    base::Result<base::os::OpenDirectory> open() const
    {
        auto directory = base::os::OpenDirectory::open(stick_.string());
        if (! directory || directory->identity() != identity_)
            return base::Result<base::os::OpenDirectory>::failure(kWentOut, stick_.string());
        return directory;
    }

    std::filesystem::path folder_, stick_; // stick_: the mount of one that can come out; empty: there is none to hold
    base::os::OpenDirectory::Identity identity_ {};
    std::string problem_;
};
} // namespace app
