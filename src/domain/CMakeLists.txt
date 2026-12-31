# domain/: the application's behaviour over the model (plan §3): the one model → engine forwarder (EngineSync), and the
# controllers the GUI and the surface call (Performer: the physical UI's engine-facing actions). Includes every module
# of layers 0–4 except platform.
app_module(domain SOURCES EngineSync.cpp PowerPolicy.cpp InputBpm.cpp Packages.cpp Arrangement.cpp SceneOps.cpp ExternalMidi.cpp FrameOps.cpp Projects.cpp
           Render.cpp PadTriggers.cpp Performer.cpp Recorder.cpp MidiImport.cpp LibraryFiles.cpp VelocityCurve.cpp FxEdits.cpp SampleEdits.cpp
           SliceEdits.cpp StepEdits.cpp GenerateKitSteps.cpp Chords.cpp NoteSteps.cpp StepChord.cpp RollEdits.cpp Slink.cpp ParamReferences.cpp PluginState.cpp SystemSettings.cpp FxPresets.cpp MidiFxEdits.cpp MidiFxFreeze.cpp MuteMemory.cpp SendHint.cpp
           WaveSource.cpp ProjectSamples.cpp PluginFiles.cpp DriftPackage.cpp
           DEPS app::base app::hal app::model app::params app::edit app::fx app::engine app::services app::plugin)
