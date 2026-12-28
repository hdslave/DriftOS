// The user preset library on disk, for any kind of preset (the generic part of the preset system): one folder per
// family under a root, one file per preset. A family is what a preset applies to: a CLAP plug-in id (sp16plugins SPEC
// 8.3, plugin/clap/UserPresets) or a built-in effect type (domain/FxPresets). Every family uses the same file format,
// the one SPEC 8.3 gives plug-in presets (and freesp16 PR #16 wrote byte for byte: CR LF line ends, two-space indent,
// no newline at the end):
//
//   <root>/<folder of the family>/p-<name>.preset
//
//   {
//     "version": 1,
//     "<id member>": "<the family>",
//     "state": "<the payload: text the family's codec gives>"
//   }
//
// The id member names the family ("pluginId" for plug-ins, "effect" for effects); the folder is the SHA-256 of the
// family in lowercase hex (plug-ins, SPEC 8.3) or the family itself (effects: a plain id). A reader accepts any JSON
// white space and member order and ignores other members.
//
// Names follow the project-name rule (base/Names.h) and have at most kMaxNameBytes bytes; they are matched with ASCII
// letters' case ignored, as FAT matches them: saving a name that exists in another case replaces that file (its name
// keeps its case). A write goes to a temporary file in the folder (not ending in .preset), is synced and renamed over
// the preset's name while the writer holds a lock on the folder (base/os FolderLock; readers need none). A file that
// is not such an object, whose version is not 1, that names another family or has no state is refused.
//
// Main thread (or a file worker); never real-time.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace presets
{
// New presets go to `path` ("" = none can be saved). `others`, such as the place an earlier version kept them, are read
// too, in this order, and a preset there is replaced, renamed and deleted where it is. `missing`: why `path` is "".
struct Places
{
    std::string path;
    std::vector<std::string> others {};
    std::string missing {};
};
// The places, or a function that says where they are now.
struct Root
{
    Root(std::string newer = {}, std::string old = {})
        : now([at = Places {std::move(newer), old.empty() ? std::vector<std::string> {} : std::vector {std::move(old)}}]
              { return at; })
    {
    }
    explicit Root(std::function<Places()> places) : now(std::move(places)) {}
    std::function<Places()> now;
};

class PresetFiles
{
public:
    static constexpr std::size_t kMaxNameBytes = 220;
    static constexpr std::size_t kMaxFileBytes = std::size_t{96} << 20; // a 64 MiB state in base64, and the rest
    static constexpr std::string_view kPrefix = "p-", kExtension = ".preset";

    enum class Folder : std::uint8_t
    {
        Sha256, // the SHA-256 of the family in lowercase hex (sp16plugins SPEC 8.3)
        Plain   // the family itself (a plain identifier: letters, digits, '-', '_', '.')
    };

    using PreviousFamily = std::string_view (*)(std::string_view);
    PresetFiles(Root root, std::string idMember, Folder folder = Folder::Sha256, PreviousFamily lookup = nullptr)
        : root_(std::move(root)), idMember_(std::move(idMember)), folder_(folder), previous_(lookup)
    {
    }
    std::string root() const { return root_.now().path; }
    const std::string& idMember() const noexcept { return idMember_; }
    bool usable() const { return ! root().empty(); }
    std::string missing() const { return root_.now().missing; } // why it is not usable(); empty: there is no reason to give

    // Why `name` cannot be a preset name ("" = it can).
    static std::string nameError(std::string_view name);
    // Two names are the same preset (ASCII case ignored, FAT's rule).
    static bool sameName(std::string_view a, std::string_view b) noexcept;

    // The family's folder under the root's path.
    std::string folderOf(const std::string& family) const { return folderIn(root(), family); }
    // The names of the family's presets, sorted (ASCII case ignored, then byte order); files whose name breaks the
    // rule are left out.
    struct Listed
    {
        std::string name;
        std::string file {}; // which file it is: its path and when it was written
    };
    std::vector<Listed> listed(const std::string& family) const; // names(), with their files
    std::vector<std::string> names(const std::string& family) const;
    // The file of `name`: the existing one (same name first, else case ignored), else the one a save would create.
    std::string pathOf(const std::string& family, const std::string& name) const;
    bool exists(const std::string& family, const std::string& name) const;
    // The preset's payload (the "state" member's text).
    base::Result<std::string> read(const std::string& family, const std::string& name) const;
    // Saves `payload` as `name`. False: a preset of that name exists (case ignored) and `replace` is false, or it is
    // not `file` (Listed::file, when given); nothing was written (the caller asks REPLACE PRESET).
    base::Result<bool> save(const std::string& family, const std::string& name, std::string_view payload,
                            bool replace, const std::string& file = {}) const;
    // Which file has preset `name` now (Listed::file; empty: none).
    std::string whichOf(const std::string& family, const std::string& name) const;
    bool onePlace(const std::string& family) const
    {
        return root_.now().others.empty() && previous(family).empty();
    }
    // Deletes preset `name` (a missing one is a failure). An older place's preset of that name then counts; the browser
    // says so. The same goes for rename(). With `file` (Listed::file) only that file: when its stick went out, another
    // place's preset of the same name is a different one.
    base::Result<void> remove(const std::string& family, const std::string& name, const std::string& file = {}) const;
    // Renames preset `from` to `to` (a change of case only is allowed). False: another preset is named `to`.
    base::Result<bool> rename(const std::string& family, const std::string& from, const std::string& to,
                              const std::string& file = {}) const;

    // The file's text for `payload` / the payload in a file's text (refused: not a preset of `family`).
    std::string encode(const std::string& family, std::string_view payload) const;
    base::Result<std::string> decode(std::string_view text, const std::string& family) const;

private:
    std::string folderIn(const std::string& root, const std::string& family) const;
    // The folder that holds preset `name`: the one of at.path, or the first other place's that has it when that one has
    // not. Empty: no place has it, and none can be written.
    // Prefer the current family across all roots. A previous family is
    // validated against its own ID and never used to write a new state.
    std::string previous(const std::string& family) const
    {
        return previous_ ? std::string(previous_(family)) : std::string {};
    }
    std::string folderWith(const Places& at, const std::string& family, const std::string& name,
                           std::string* previousId = nullptr) const;
    static std::string noFolder(const Places& at); // the message

    Root root_;
    std::string idMember_;
    Folder folder_;
    PreviousFamily previous_;
};

// SAVE writes over a preset without a question when the file still holds what the sound started from, and REPLACE over the
// file it was asked about: another stick, a stick that went out or SAVE TO can have put a different preset behind the name.
class SaveCheck
{
public:
    // SAVE as `name` needs no question. `holds`: the preset's file holds what the sound started from.
    bool same(const PresetFiles& files, const std::string& family, const std::string& name,
              const std::function<bool()>& holds);
    // The question is about the file that `name` has now.
    void ask(const PresetFiles& files, const std::string& family, const std::string& name);
    std::string take() { return std::exchange(file_, {}); } // the file that the save may replace; empty: any

private:
    std::string file_;
};

// RFC 4648 base64 with '=' padding (the form SPEC 8.3 asks for a plug-in's state bytes).
std::string toBase64(std::span<const std::byte> bytes);
// Whole groups of four, '=' only as the padding of the last one; nullopt for anything else.
std::optional<std::vector<std::byte>> fromBase64(std::string_view s);
// Writes `bytes` to `path` crash-safely: a synced temporary next to it, renamed over it, the folder synced.
base::Result<void> writeAtomically(const std::string& path, std::span<const std::byte> bytes);
} // namespace presets
