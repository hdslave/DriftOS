// UNIVERSAL PROJECT LOADING: what each source app's rules file provides (sources/*.cpp, one file per app) and the one
// table that ties them together (Sources.cpp). README.md beside this file says how to update a file when its app
// changes. Internal to services/universal.
#pragma once

#include "model/Scene.h"
#include "services/store/Cbor.h"
#include "services/universal/Universal.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace services::universal
{
// What a chunk's content shows of the app that wrote it last (Detect.cpp asks every app's file).
struct Trace
{
    bool driftOs = false;     // a member only this app writes
    bool family = false;        // a shape only freesp16 and LiveSP16 write (a save by this app would have dropped it)
    bool freesp16 = false;      // a shape only freesp16 writes (a save by this app would have dropped it)
    bool freesp16Carried = false; // a value only freesp16 writes that this app keeps: which app of the pair, never who
                                  // saved the chunk last (this app may have kept it through its own save)
    bool liveSp16 = false;      // a shape only LiveSP16 writes
    bool strong() const noexcept { return family || freesp16 || liveSp16; }
};
Trace traceOf(int chunk, const store::cbor::Value& value); // chunk -1: project.cbor
void driftOsTrace(int chunk, const store::cbor::Value& value, Trace& trace);

// Where an app keeps its bundles, relative to a root (a volume's mount point, the folder the apps' desktop data folders
// share), and the data folder its "$Lib/" sample paths are relative to: its data folder as the boot menu binds it
// (<id>-data/<id>), as a desktop build keeps it (<id>), and its SAVE TO USB folder.
struct SourceFolder
{
    App app;
    std::string_view projects; // a folder of <name>.sixteen bundles
    std::string_view library;  // the app's data folder ($Lib) for those bundles
};
std::span<const SourceFolder> sourceFolders() noexcept;
// The folder entry `bundle` is in, and the root it is below.
struct FolderMatch
{
    const SourceFolder* folder = nullptr;
    std::filesystem::path root;
};
FolderMatch folderOf(const std::filesystem::path& bundle);

// Report texts, as the screens name things: "SCENE 3", "SCENE 3 › TRACK 5".
std::string sceneWhere(int scene);
std::string trackWhere(int scene, int track);

namespace sources
{
// freesp16 and LiveSP16 together (sources/Freesp16Family.cpp): what both changed the same way.
void familyTrace(int chunk, const store::cbor::Value&, Trace&);
void familyRaw(int chunk, store::cbor::Value&, Report&);
void familyScene(model::Scene&, int scene, Report&);
// Once an open, when any scene went through familyScene: what its stock timing brings besides their times.
void familyNotes(Report&);
// freesp16 alone (sources/Freesp16.cpp).
void freesp16Trace(int chunk, const store::cbor::Value&, Trace&);
// Who saved the chunk: freesp16 (its folder), either app of the pair (no folder: App::Freesp16Family), or LiveSP16
// (its folder), which keeps freesp16's TRACK LENGTH and DIRECT OUT unread and plays without them.
enum class Saver { Freesp16, Either, LiveSp16 };
void freesp16Raw(int chunk, store::cbor::Value&, Report&, Saver);
// remapEffects false: effects 15–20 stay this app's, each with a note (freesp16 or LiveSP16 unknown, see Sources.cpp).
void freesp16Scene(model::Scene&, int scene, Report&, bool remapEffects);
// LiveSP16 alone (sources/LiveSp16.cpp).
void liveSp16Trace(int chunk, const store::cbor::Value&, Trace&);
void liveSp16Raw(int chunk, store::cbor::Value&, Report&);
void liveSp16Scene(model::Scene&, int scene, Report&);
// A chunk LiveSP16 saved: an effect past its last (PLUGIN) played dry there, so it is OFF here, with a note naming it
// (sources/Freesp16.cpp, which knows freesp16's names). Not for Freesp16Family, where freesp16's 15–20 are converted.
void liveSp16Effects(model::Scene&, int scene, Report&);
// freesp16's effect `theirNumber` (15–20) as freesp16Scene converts it: its knob `knob` (0–5) means the same here (a
// port, or a knob whose law is the same), means it by another law, or has no counterpart here.
enum class KnobFate { Same, Changed, Dropped };
KnobFate freesp16Knob(int theirNumber, int knob);
const char* freesp16EffectName(int theirNumber);
} // namespace sources

// The rules for a chunk `app` wrote (Sources.cpp). The chunk's tree is converted before it is decoded (tags and shapes
// the apps put in different places), the decoded scene after (laws: values whose meaning changed). Freesp16Family runs
// both apps' own rules too: each acts only on shapes its app writes. DriftOs and Sp16App change nothing here.
// `trace`: what the chunk showed (Detect.cpp).
void convertRaw(App, int chunk, store::cbor::Value&, Report&);
void convertScene(App, model::Scene&, int scene, const Trace& trace, Report&);
} // namespace services::universal
